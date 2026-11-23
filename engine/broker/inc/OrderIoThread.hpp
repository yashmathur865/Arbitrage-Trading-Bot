#pragma once

// OrderIoThread.hpp — dedicated thread for all Binance REST order communication.
//
// Threading model:
//   Hot thread:       tryPushSignal() → signalRing_ → OrderIoThread
//   OrderIoThread:    drives LegRiskStateMachine through each REST call
//   OrderIoThread:    resultRing_ → tryPopResult() ← hot thread
//
// The hot thread queues one TradingSignal per profitable opportunity.
// The OrderIoThread pops it, executes the three-leg sequence synchronously
// (each submitMarketOrder blocks ~50–200ms), and pushes an AttemptSummary.
//
// Ring capacity is 16 slots: only one attempt executes at a time (market
// orders are fire-and-wait), so the ring acts as a bounded backpressure valve.
//
// Inventory deltas from each fill are forwarded to the KillSwitch so that
// risk limits are enforced in real-time as legs execute.
//
// Implementation in OrderIoThread.cpp.

#include "book/inc/CrossRateSnapshot.hpp"
#include "broker/inc/BinanceAuthenticator.hpp"
#include "broker/inc/BinanceOrderRestClient.hpp"
#include "broker/inc/KillSwitch.hpp"
#include "broker/inc/LegRiskStateMachine.hpp"
#include "broker/inc/ListenKeyManager.hpp"
#include "broker/inc/OrderTypes.hpp"
#include "broker/inc/RateLimiter.hpp"
#include "broker/inc/UserDataStreamClient.hpp"
#include "broker/inc/WebSocketOrderClient.hpp"
#include "exchange/inc/ExchangeRulesGuard.hpp"
#include "harness/inc/SpscRing.hpp"
#include "strategy/inc/TriangularOpportunity.hpp"

#include <atomic>
#include <cstdint>
#include <thread>
#include <type_traits>

namespace arbitrage::broker {

// ---------------------------------------------------------------------------
// TradingSignal — queued by the hot thread for each actionable opportunity.
// Carries the opportunity plus the snapshot prices required for leg sizing.
// ---------------------------------------------------------------------------
struct TradingSignal
{
    arbitrage::strategy::TriangularOpportunity opportunity;
    arbitrage::book::CrossRateSnapshot         snapshot;
};

static_assert(std::is_trivially_copyable_v<TradingSignal>,
    "TradingSignal must be trivially copyable for SPSC ring transport");

// ---------------------------------------------------------------------------
// AttemptSummary — result pushed back after each attempt completes.
// ---------------------------------------------------------------------------
struct AttemptSummary
{
    uint64_t                   attemptSequenceNumber{ 0u };
    LegRiskStateMachine::State finalState{ LegRiskStateMachine::State::Idle };
    int64_t                    realizedPnlUsdtTicks{ 0 };
    int64_t                    netEthInventoryLots{ 0 };
    int64_t                    netBtcInventoryLots{ 0 };
    // Phase 7 — execution timing for ExecutionMetrics
    uint64_t signalCaptureTimestampTicks{ 0u };   // from opportunity.captureTimestampTicks
    uint64_t allLegsFilledTimestampTicks{ 0u };   // rdtsc after final submitMarketOrder
    int64_t  predictedPnlBasisPoints{ 0 };        // from opportunity.netProfitBasisPoints
};

static_assert(std::is_trivially_copyable_v<AttemptSummary>,
    "AttemptSummary must be trivially copyable for SPSC ring transport");

// ---------------------------------------------------------------------------
class OrderIoThread
{
public:
    static constexpr std::size_t kRingCapacity = 16u;

    using SignalRing = arbitrage::harness::SpscRing<TradingSignal, kRingCapacity>;
    using ResultRing = arbitrage::harness::SpscRing<AttemptSummary, kRingCapacity>;

    OrderIoThread(const BinanceAuthenticator& authenticator,
                  KillSwitch&                  killSwitch,
                  bool                         useTestnet,
                  int                          restTimeoutMs = 0);

    // Attach the exchange-rules guard.  Call before start().  Without a guard the
    // thread refuses every attempt: orders are never sent against unverified rules.
    void setRulesGuard(arbitrage::exchange::ExchangeRulesGuard* guard) noexcept;

    // True when no attempt is queued or executing.  Used to drain in-flight work
    // before a guarded shutdown; poll it a few times, since the check races the
    // instant between a signal being popped and its attempt being counted.
    [[nodiscard]] bool isQuiescent() const noexcept;

    // Called by the hot thread to queue a new trade signal.
    // Returns false if the ring is full or the kill switch is triggered.
    [[nodiscard]] bool tryPushSignal(const TradingSignal& signal) noexcept;

    // Called by the hot thread to retrieve one completed attempt summary.
    [[nodiscard]] bool tryPopResult(AttemptSummary& summary) noexcept;

    // Pins the order I/O thread to coreIndex and begins processing.
    // start() also attempts to connect the WebSocket order client.
    void start(int coreIndex) noexcept;

    // Drains the signal ring and waits for the thread to join.
    void stop() noexcept;

    // Metrics — valid after stop() (all fills have been processed).
    [[nodiscard]] uint64_t totalAttempts()  const noexcept;
    [[nodiscard]] uint64_t totalCompleted() const noexcept;
    [[nodiscard]] uint64_t totalUnwound()   const noexcept;
    [[nodiscard]] uint64_t totalAborted()   const noexcept;

private:
    const BinanceAuthenticator& authenticator_;
    KillSwitch&                  killSwitch_;
    bool                         useTestnet_;
    int                          restTimeoutMs_{ 0 };

    BinanceOrderRestClient orderClient_;    // REST fallback (always available)
    WebSocketOrderClient   wsOrderClient_;  // WS primary (faster; may be unavailable)
    ListenKeyManager       listenKeyManager_;  // UDS keep-alive
    UserDataStreamClient   userDataStream_;    // push fill monitoring
    RateLimiter            rateLimiter_;
    LegRiskStateMachine    stateMachine_;
    arbitrage::exchange::ExchangeRulesGuard* rulesGuard_{ nullptr };

    // Attempts popped from the signal ring / completed; equal when idle.
    std::atomic<uint64_t> attemptsStarted_{ 0u };
    std::atomic<uint64_t> attemptsFinished_{ 0u };

    SignalRing signalRing_{};
    ResultRing resultRing_{};

    std::atomic<bool> shouldStop_{ false };
    std::thread       thread_{};

    // Metrics updated by the order I/O thread only.
    uint64_t totalAttempts_{ 0u };
    uint64_t totalCompleted_{ 0u };
    uint64_t totalUnwound_{ 0u };
    uint64_t totalAborted_{ 0u };

    void threadLoop() noexcept;
    void processSignal(const TradingSignal& signal) noexcept;
};

}  // namespace arbitrage::broker
