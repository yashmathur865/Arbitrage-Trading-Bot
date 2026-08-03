#include "broker/inc/OrderIoThread.hpp"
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
    bool                         useTestnet)
    : authenticator_{ authenticator }
    , killSwitch_{ killSwitch }
    , useTestnet_{ useTestnet }
    , orderClient_{ authenticator, useTestnet }
{}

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
            processSignal(signal);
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

    if (!stateMachine_.attempt(signal.opportunity, signal.snapshot))
        return;

    ++totalAttempts_;

    while (stateMachine_.needsOrderSubmission())
    {
        if (!killSwitch_.isTradingAllowed())
            break;
        if (!rateLimiter_.canSendOrder())
            break;

        // Stamp a unique clientOrderId (rdtsc timestamp) before submitting.
        OrderRequest orderRequest   = stateMachine_.currentOrderRequest();
        orderRequest.clientOrderId  = readCurrentTimestamp().ticks;

        // Record inventory state before this fill for delta computation.
        const int64_t prevEthLots = stateMachine_.netEthInventoryLots();
        const int64_t prevBtcLots = stateMachine_.netBtcInventoryLots();

        // Submit the market order (blocks until exchange responds, ~50-200 ms).
        const OrderResult result = orderClient_.submitMarketOrder(orderRequest);
        rateLimiter_.recordOrderSent();

        // Refresh the heartbeat immediately after each blocking REST call so the
        // Python watchdog never observes a stale file during a multi-leg sequence.
        // A 3-leg trade can block for 150-600 ms; without this the watchdog
        // (2-second staleness threshold) could fire a spurious emergency cancel-all.
        killSwitch_.writeHeartbeat();

        // Advance the state machine.
        stateMachine_.onOrderResult(result);

        // Forward inventory deltas to the KillSwitch for real-time risk checks.
        const int64_t ethDelta = stateMachine_.netEthInventoryLots() - prevEthLots;
        const int64_t btcDelta = stateMachine_.netBtcInventoryLots() - prevBtcLots;

        if (ethDelta != 0)
        {
            // ETH changes use the symbol of the order that caused them.
            killSwitch_.updateInventory(orderRequest.symbolId, ethDelta, 0LL);
        }
        if (btcDelta != 0)
        {
            // BTC changes always map to BTCUSDT from KillSwitch's perspective.
            killSwitch_.updateInventory(SymbolId::BtcUsdt, btcDelta, 0LL);
        }
    }

    // Build and push the attempt summary to the result ring.
    // If the ring is full (hot thread behind on draining), the summary is
    // dropped.  Metrics will be stale but safety is unaffected.
    AttemptSummary summary{};
    summary.attemptSequenceNumber = stateMachine_.attemptSequenceNumber();
    summary.finalState            = stateMachine_.state();
    summary.realizedPnlUsdtTicks  = stateMachine_.realizedPnlUsdtTicks();
    summary.netEthInventoryLots   = stateMachine_.netEthInventoryLots();
    summary.netBtcInventoryLots   = stateMachine_.netBtcInventoryLots();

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
