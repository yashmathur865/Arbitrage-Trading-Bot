#include "broker/inc/LiveBroker.hpp"

namespace arbitrage::broker {

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

LiveBroker::LiveBroker(
    const BinanceAuthenticator&   authenticator,
    const KillSwitch::RiskLimits& riskLimits,
    bool                          useTestnet)
    : authenticator_{ authenticator }
    , emergencyOrderClient_{ authenticator, useTestnet }
    , killSwitch_{ &emergencyOrderClient_, riskLimits }
    , orderIoThread_{ authenticator, killSwitch_, useTestnet }
{}

LiveBroker::~LiveBroker() noexcept
{
    stop();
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
                break;
            case LegRiskStateMachine::State::UnwindComplete:
                ++totalTradesUnwound_;
                break;
            case LegRiskStateMachine::State::Aborted:
                ++totalTradesAborted_;
                break;
            default:
                break;
        }
    }
}

// ---------------------------------------------------------------------------
// start / stop
// ---------------------------------------------------------------------------

void LiveBroker::start(int orderIoThreadCoreIndex) noexcept
{
    orderIoThread_.start(orderIoThreadCoreIndex);
}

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

KillSwitch& LiveBroker::killSwitch() noexcept
{
    return killSwitch_;
}

}  // namespace arbitrage::broker
