#include "broker/inc/LiveBroker.hpp"
#include "broker/inc/StartupSafety.hpp"

#include <chrono>
#include <cstdio>
#include <fcntl.h>
#include <unistd.h>

namespace arbitrage::broker {

using namespace std::chrono;

// ---------------------------------------------------------------------------
// Alert file helpers
// ---------------------------------------------------------------------------

namespace {

// 32-byte aborted alert record written via pwrite() to the alert file.
struct AbortedAlert
{
    uint64_t timestampMs;
    uint64_t attemptSequenceNumber;
    int64_t  residualEthInventoryLots;
    int64_t  residualBtcInventoryLots;
};
static_assert(sizeof(AbortedAlert) == 32u);

}  // namespace

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

LiveBroker::LiveBroker(
    const BinanceAuthenticator&   authenticator,
    const KillSwitch::RiskLimits& riskLimits,
    bool                          useTestnet,
    int                           restTimeoutMs)
    : authenticator_{ authenticator }
    , emergencyOrderClient_{ authenticator, useTestnet, restTimeoutMs }
    , killSwitch_{ &emergencyOrderClient_, riskLimits }
    , orderIoThread_{ authenticator, killSwitch_, useTestnet, restTimeoutMs }
    , balanceChecker_{ authenticator, useTestnet }
    , maximumTradesPerMinute_{ riskLimits.maximumTradesPerMinute }
    , minuteWindowStart_{ steady_clock::now() }
{}

LiveBroker::~LiveBroker() noexcept
{
    stop();
    if (abortedAlertFd_ >= 0)
    {
        ::close(abortedAlertFd_);
        abortedAlertFd_ = -1;
    }
}

// ---------------------------------------------------------------------------
// attemptTrade — hot thread entry point
// ---------------------------------------------------------------------------

bool LiveBroker::attemptTrade(
    const arbitrage::strategy::TriangularOpportunity& opportunity,
    const arbitrage::book::CrossRateSnapshot&          snapshot) noexcept
{
    if (!killSwitch_.isTradingAllowed())
        return false;

    // No new attempt unless the exchange's rules are verified and unchanged.
    if (rulesGuard_ == nullptr || !rulesGuard_->isTradingAllowed())
        return false;
    if (maximumTradesPerMinute_ > 0u)
    {
        const auto now      = steady_clock::now();
        const auto windowAge =
            duration_cast<seconds>(now - minuteWindowStart_).count();
        if (windowAge >= 60)
        {
            minuteWindowStart_         = now;
            tradesAttemptedThisMinute_ = 0u;
        }
        if (tradesAttemptedThisMinute_ >= maximumTradesPerMinute_)
            return false;
        ++tradesAttemptedThisMinute_;
    }

    TradingSignal signal{};
    signal.opportunity = opportunity;
    signal.snapshot    = snapshot;

    if (!orderIoThread_.tryPushSignal(signal))
        return false;

    ++totalTradesAttempted_;
    return true;
}

// ---------------------------------------------------------------------------
// processCompletedAttempts — drain results and update metrics
// ---------------------------------------------------------------------------

void LiveBroker::processCompletedAttempts() noexcept
{
    AttemptSummary summary{};
    while (orderIoThread_.tryPopResult(summary))
    {
        realizedPnlUsdtTicks_ += summary.realizedPnlUsdtTicks;

        switch (summary.finalState)
        {
            case LegRiskStateMachine::State::Complete:
                ++totalTradesCompleted_;
                executionMetrics_.recordAttempt(
                    summary.signalCaptureTimestampTicks,
                    summary.allLegsFilledTimestampTicks,
                    summary.predictedPnlBasisPoints,
                    /* realizedPnlBps ≈ */ summary.realizedPnlUsdtTicks / 100LL,
                    true);
                break;
            case LegRiskStateMachine::State::UnwindComplete:
                ++totalTradesUnwound_;
                executionMetrics_.recordAttempt(
                    summary.signalCaptureTimestampTicks,
                    summary.allLegsFilledTimestampTicks,
                    summary.predictedPnlBasisPoints,
                    summary.realizedPnlUsdtTicks / 100LL,
                    false);
                break;
            case LegRiskStateMachine::State::Aborted:
            {
                ++totalTradesAborted_;
                // Write alert file for Python watchdog (6.7).
                if (abortedAlertFd_ >= 0)
                {
                    const auto tsMs = static_cast<uint64_t>(
                        duration_cast<milliseconds>(
                            system_clock::now().time_since_epoch()).count());
                    AbortedAlert alert{};
                    alert.timestampMs              = tsMs;
                    alert.attemptSequenceNumber    = summary.attemptSequenceNumber;
                    alert.residualEthInventoryLots = summary.netEthInventoryLots;
                    alert.residualBtcInventoryLots = summary.netBtcInventoryLots;
                    static_cast<void>(
                        ::pwrite(abortedAlertFd_, &alert, sizeof(alert), 0));
                    std::fprintf(stderr,
                                 "[LiveBroker] ABORTED POSITION — ETH=%lld lots BTC=%lld lots."
                                 " Alert written to /tmp/arbitrage_aborted_alert.bin\n",
                                 static_cast<long long>(alert.residualEthInventoryLots),
                                 static_cast<long long>(alert.residualBtcInventoryLots));
                }
                break;
            }
            default:
                break;
        }
    }
}

// ---------------------------------------------------------------------------
// start — startup safety + exchange info + launch thread
// ---------------------------------------------------------------------------

void LiveBroker::start(int orderIoThreadCoreIndex) noexcept
{
    // Fail closed, before anything else: without a verified rules guard no order can
    // be validated, so the order thread is never started and nothing is ever sent.
    if (rulesGuard_ == nullptr || !rulesGuard_->isTradingAllowed())
    {
        std::fprintf(stderr,
                     "[LiveBroker] No verified exchange-rules guard \u2014 refusing to start "
                     "order execution (kill switch triggered).\n");
        killSwitch_.triggerKillSwitch();
        return;
    }

    // Open the aborted-alert file (create / truncate on startup).
    abortedAlertFd_ = ::open("/tmp/arbitrage_aborted_alert.bin",
                              O_WRONLY | O_CREAT, 0644);

    // Verify account has sufficient balance (Phase 7.5).
    if (!balanceChecker_.refresh())
        std::fprintf(stderr, "[LiveBroker] Balance check failed \u2014 continuing with unknown balance.\n");

    // Run startup safety: cancel all orphaned open orders.
    const StartupSafetyResult safetyResult = runStartupSafety(emergencyOrderClient_);
    if (!safetyResult.success)
    {
        std::fprintf(stderr,
                     "[LiveBroker] Startup safety failed — triggering kill switch.\n");
        killSwitch_.triggerKillSwitch();
        return;
    }

    // The guard was verified at the top of this function; the rules are re-checked on
    // every attempt boundary by OrderIoThread, so the thread can start now.
    orderIoThread_.start(orderIoThreadCoreIndex);
}

// ---------------------------------------------------------------------------
// Rules guard / quiescence
// ---------------------------------------------------------------------------

void LiveBroker::setRulesGuard(arbitrage::exchange::ExchangeRulesGuard* guard) noexcept
{
    rulesGuard_ = guard;
    orderIoThread_.setRulesGuard(guard);
}

bool LiveBroker::isQuiescent() const noexcept
{
    return orderIoThread_.isQuiescent();
}

// ---------------------------------------------------------------------------
// stop
// ---------------------------------------------------------------------------

void LiveBroker::stop() noexcept
{
    orderIoThread_.stop();
    processCompletedAttempts();
}

// ---------------------------------------------------------------------------
// Metrics
// ---------------------------------------------------------------------------

uint64_t LiveBroker::totalTradesAttempted() const noexcept { return totalTradesAttempted_; }
uint64_t LiveBroker::totalTradesCompleted() const noexcept { return totalTradesCompleted_; }
uint64_t LiveBroker::totalTradesUnwound()   const noexcept { return totalTradesUnwound_;   }
uint64_t LiveBroker::totalTradesAborted()   const noexcept { return totalTradesAborted_;   }
int64_t  LiveBroker::realizedPnlUsdtTicks() const noexcept { return realizedPnlUsdtTicks_; }
KillSwitch& LiveBroker::killSwitch() noexcept             { return killSwitch_; }
const KillSwitch& LiveBroker::killSwitch() const noexcept { return killSwitch_; }
const ExecutionMetrics& LiveBroker::executionMetrics() const noexcept { return executionMetrics_; }

}  // namespace arbitrage::broker
