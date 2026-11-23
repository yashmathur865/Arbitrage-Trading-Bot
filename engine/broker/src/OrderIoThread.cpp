#include "broker/inc/OrderIoThread.hpp"
#include "broker/inc/OrderQuantityValidator.hpp"
#include "exchange/inc/BinanceTypes.hpp"
#include "harness/inc/CpuClock.hpp"
#include "platform/inc/ThreadControl.hpp"

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

namespace arbitrage::broker {

using namespace arbitrage::exchange;
using namespace arbitrage::harness;
using namespace arbitrage::platform;

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

OrderIoThread::OrderIoThread(
    const BinanceAuthenticator& authenticator,
    KillSwitch&                  killSwitch,
    bool                         useTestnet,
    int                          restTimeoutMs)
    : authenticator_{ authenticator }
    , killSwitch_{ killSwitch }
    , useTestnet_{ useTestnet }
    , restTimeoutMs_{ restTimeoutMs }
    , orderClient_{ authenticator, useTestnet, restTimeoutMs }
    , wsOrderClient_{ authenticator, useTestnet, (restTimeoutMs > 0) ? restTimeoutMs : 5'000 }
    , listenKeyManager_{ authenticator, useTestnet }
    , userDataStream_{ listenKeyManager_, useTestnet }
{}

void OrderIoThread::setRulesGuard(arbitrage::exchange::ExchangeRulesGuard* guard) noexcept
{
    rulesGuard_ = guard;
}

bool OrderIoThread::isQuiescent() const noexcept
{
    return signalRing_.isEmpty() &&
           attemptsStarted_.load(std::memory_order_acquire) ==
           attemptsFinished_.load(std::memory_order_acquire);
}

// ---------------------------------------------------------------------------
// Hot-thread-side methods
// ---------------------------------------------------------------------------

bool OrderIoThread::tryPushSignal(const TradingSignal& signal) noexcept
{
    if (!killSwitch_.isTradingAllowed())
        return false;
    return signalRing_.tryPush(signal);
}

bool OrderIoThread::tryPopResult(AttemptSummary& summary) noexcept
{
    return resultRing_.tryPop(summary);
}

// ---------------------------------------------------------------------------
// Thread management
// ---------------------------------------------------------------------------

void OrderIoThread::start(int coreIndex) noexcept
{
    shouldStop_.store(false, std::memory_order_relaxed);

    // Attempt to obtain User Data Stream listen key and start its keep-alive.
    if (listenKeyManager_.obtain())
    {
        listenKeyManager_.start();
        userDataStream_.start();
    }

    // Attempt WebSocket order API connection (non-fatal if it fails — REST fallback).
    if (wsOrderClient_.connect())
        std::printf("[OrderIoThread] WebSocket order client connected (low-latency path active)\n");
    else
        std::fprintf(stderr, "[OrderIoThread] WS connect failed — using REST fallback\n");

    thread_ = std::thread([this, coreIndex]() noexcept
    {
        static_cast<void>(pinCurrentThreadToCore(coreIndex));
        static_cast<void>(setCurrentThreadName("arbitrage/order_io"));
        threadLoop();
    });
}

void OrderIoThread::stop() noexcept
{
    if (!thread_.joinable())
        return;
    shouldStop_.store(true, std::memory_order_release);
    thread_.join();
    userDataStream_.stop();
    listenKeyManager_.stop();
    wsOrderClient_.disconnect();
}

// ---------------------------------------------------------------------------
// Metrics
// ---------------------------------------------------------------------------

uint64_t OrderIoThread::totalAttempts()  const noexcept { return totalAttempts_;  }
uint64_t OrderIoThread::totalCompleted() const noexcept { return totalCompleted_; }
uint64_t OrderIoThread::totalUnwound()   const noexcept { return totalUnwound_;   }
uint64_t OrderIoThread::totalAborted()   const noexcept { return totalAborted_;   }

// ---------------------------------------------------------------------------
// threadLoop
// ---------------------------------------------------------------------------

void OrderIoThread::threadLoop() noexcept
{
    TradingSignal signal{};

    while (!shouldStop_.load(std::memory_order_relaxed))
    {
        if (signalRing_.tryPop(signal))
        {
            attemptsStarted_.fetch_add(1u, std::memory_order_release);
            processSignal(signal);
            attemptsFinished_.fetch_add(1u, std::memory_order_release);
        }
        else
        {
            // Spin-wait: _mm_pause avoids memory-ordering pipeline stalls on x86.
#if defined(__x86_64__) || defined(_M_X64)
            _mm_pause();
#else
            std::this_thread::yield();
#endif
        }
    }
}

// ---------------------------------------------------------------------------
// processSignal — drives the LegRiskStateMachine through all legs.
// ---------------------------------------------------------------------------

void OrderIoThread::processSignal(const TradingSignal& signal) noexcept
{
    if (!killSwitch_.isTradingAllowed())
        return;

    // The rules gate is checked once, here, at the attempt boundary — never between
    // legs.  A trade that has started must finish or unwind; only NEW attempts stop.
    if (rulesGuard_ == nullptr || !rulesGuard_->isTradingAllowed())
        return;

    if (!stateMachine_.attempt(signal.opportunity, signal.snapshot))
        return;

    ++totalAttempts_;

    uint64_t allLegsFilledTimestampTicks = 0u;

    while (stateMachine_.needsOrderSubmission())
    {
        if (!killSwitch_.isTradingAllowed())
            break;
        if (!rateLimiter_.canSendOrder())
            break;

        // Stamp a unique clientOrderId (rdtsc timestamp) before submitting.
        OrderRequest orderRequest   = stateMachine_.currentOrderRequest();
        orderRequest.clientOrderId  = readCurrentTimestamp().ticks;

        // Validate and adjust the quantity against the exchange's verified rules.
        // There is no "skip if unavailable" path: the guard was checked at the top of
        // this attempt, and an order that fails validation is never sent.
        {
            const auto& limits = rulesGuard_->rules().limitsFor(orderRequest.symbolId);
            int64_t estimatedPriceTicks = 0;
            switch (orderRequest.symbolId)
            {
                case arbitrage::exchange::SymbolId::BtcUsdt:
                    estimatedPriceTicks = (orderRequest.side == OrderSide::Buy)
                        ? signal.snapshot.btcUsdtBestAskPriceTicks
                        : signal.snapshot.btcUsdtBestBidPriceTicks;
                    break;
                case arbitrage::exchange::SymbolId::EthUsdt:
                    estimatedPriceTicks = (orderRequest.side == OrderSide::Buy)
                        ? signal.snapshot.ethUsdtBestAskPriceTicks
                        : signal.snapshot.ethUsdtBestBidPriceTicks;
                    break;
                case arbitrage::exchange::SymbolId::EthBtc:
                    estimatedPriceTicks = (orderRequest.side == OrderSide::Buy)
                        ? signal.snapshot.ethBtcBestAskPriceTicks
                        : signal.snapshot.ethBtcBestBidPriceTicks;
                    break;
                default:
                    break;
            }
            const ValidationResult validation =
                validateAndAdjustQuantity(orderRequest, limits, estimatedPriceTicks);
            if (!validation.valid)
            {
                std::fprintf(stderr, "[OrderIoThread] order not sent (%s): %s\n",
                             orderRequest.symbolId == SymbolId::BtcUsdt ? "BTCUSDT" :
                             orderRequest.symbolId == SymbolId::EthUsdt ? "ETHUSDT" : "ETHBTC",
                             validation.failureReason());
                OrderResult localError{};
                localError.status = OrderStatus::LocalError;
                stateMachine_.onOrderResult(localError);
                continue;
            }
            orderRequest.quantityLots = validation.adjustedQuantityLots;
        }

        const int64_t prevEthLots = stateMachine_.netEthInventoryLots();
        const int64_t prevBtcLots = stateMachine_.netBtcInventoryLots();

        // Use WebSocket order client if connected (Phase 7 low-latency path);
        // fall back to REST if not connected or WS fails.
        const OrderResult result = wsOrderClient_.isConnected()
            ? wsOrderClient_.submitMarketOrder(orderRequest)
            : orderClient_.submitMarketOrder(orderRequest);

        rateLimiter_.recordOrderSent();
        killSwitch_.writeHeartbeat();

        // The exchange rejected the order on a trading-rule filter our validator had
        // accepted, or a fill carried digits finer than our scale: our model of the
        // rules is wrong.  The guard re-verifies immediately and closes the gate.
        if ((result.flags & kResultFilterRejection) != 0u)
            rulesGuard_->reportFilterRejection();
        if ((result.flags & kResultInexactQuantity) != 0u)
            rulesGuard_->reportPrecisionLoss("order fill");

        // Stamp when the final leg fills for execution latency measurement.
        if (!stateMachine_.needsOrderSubmission() ||
            result.status == OrderStatus::Filled ||
            result.status == OrderStatus::PartiallyFilled)
        {
            allLegsFilledTimestampTicks = readCurrentTimestamp().ticks;
        }

        stateMachine_.onOrderResult(result);

        const int64_t ethDelta = stateMachine_.netEthInventoryLots() - prevEthLots;
        const int64_t btcDelta = stateMachine_.netBtcInventoryLots() - prevBtcLots;

        if (ethDelta != 0)
            killSwitch_.updateInventory(orderRequest.symbolId, ethDelta, 0LL);
        if (btcDelta != 0)
            killSwitch_.updateInventory(SymbolId::BtcUsdt, btcDelta, 0LL);
    }

    // Build and push the attempt summary (includes timing for ExecutionMetrics).
    AttemptSummary summary{};
    summary.attemptSequenceNumber         = stateMachine_.attemptSequenceNumber();
    summary.finalState                    = stateMachine_.state();
    summary.realizedPnlUsdtTicks          = stateMachine_.realizedPnlUsdtTicks();
    summary.netEthInventoryLots           = stateMachine_.netEthInventoryLots();
    summary.netBtcInventoryLots           = stateMachine_.netBtcInventoryLots();
    summary.signalCaptureTimestampTicks   = signal.opportunity.captureTimestampTicks;
    summary.allLegsFilledTimestampTicks   = allLegsFilledTimestampTicks;
    summary.predictedPnlBasisPoints       = signal.opportunity.netProfitBasisPoints;

    static_cast<void>(resultRing_.tryPush(summary));

    // Report realized PnL to the KillSwitch for drawdown limit enforcement.
    if (summary.finalState == LegRiskStateMachine::State::Complete ||
        summary.finalState == LegRiskStateMachine::State::UnwindComplete)
    {
        // Zero inventory delta; PnL update only.
        killSwitch_.updateInventory(SymbolId::BtcUsdt, 0LL, summary.realizedPnlUsdtTicks);
    }

    // Update thread-local metrics.
    switch (summary.finalState)
    {
        case LegRiskStateMachine::State::Complete:
            ++totalCompleted_;
            break;
        case LegRiskStateMachine::State::UnwindComplete:
            ++totalUnwound_;
            break;
        case LegRiskStateMachine::State::Aborted:
            ++totalAborted_;
            break;
        default:
            break;
    }
}

}  // namespace arbitrage::broker
