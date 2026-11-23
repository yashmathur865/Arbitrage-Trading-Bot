#pragma once

// LiveBroker.hpp — composition root for live triangular arbitrage execution.
//
// Wires together all Phase 5 broker components:
//
//   BinanceOrderRestClient (emergency)  ← KillSwitch::executeEmergencyCancelAll()
//   KillSwitch                          ← risk enforcement + heartbeat
//   OrderIoThread                       ← REST execution on a dedicated pinned thread
//     └─ BinanceOrderRestClient (normal)← order submission
//     └─ RateLimiter                    ← Binance rate-limit enforcement
//     └─ LegRiskStateMachine            ← three-leg state machine
//
// Hot thread flow:
//   1. attemptTrade(opportunity, snapshot)  — non-blocking; queues to OrderIoThread
//   2. processCompletedAttempts()          — drain result ring; update metrics
//
// OrderIoThread flow (on its own pinned core):
//   Pop signal → attempt() → [submit, fill] × 3 → push summary → update KillSwitch
//
// Two separate BinanceOrderRestClient instances are used intentionally:
//   • emergencyOrderClient_ is called only from KillSwitch (rare, can block).
//   • OrderIoThread has its own instance for normal order traffic.
//   BinanceOrderRestClient is stateless (each sendRequest creates a TlsConnection)
//   so two instances sharing the same BinanceAuthenticator is thread-safe.
//
// Implementation in LiveBroker.cpp.

#include "book/inc/CrossRateSnapshot.hpp"
#include "broker/inc/BinanceAuthenticator.hpp"
#include "broker/inc/BinanceOrderRestClient.hpp"
#include "broker/inc/BalanceChecker.hpp"
#include "broker/inc/ExecutionMetrics.hpp"
#include "broker/inc/KillSwitch.hpp"
#include "broker/inc/OrderIoThread.hpp"
#include "strategy/inc/TriangularOpportunity.hpp"

#include <chrono>
#include <atomic>
#include <cstdint>

namespace arbitrage::broker {

// ---------------------------------------------------------------------------
class LiveBroker
{
public:
    LiveBroker(const BinanceAuthenticator&   authenticator,
               const KillSwitch::RiskLimits& riskLimits,
               bool                          useTestnet,
               int                           restTimeoutMs = 0);

    ~LiveBroker() noexcept;

    LiveBroker(const LiveBroker&)            = delete;
    LiveBroker& operator=(const LiveBroker&) = delete;

    // Called by the hot thread after strategy signal detection.
    // Non-blocking: queues the signal onto the OrderIoThread's SPSC ring.
    // Returns false if:
    //   • kill switch is triggered
    //   • signal ring is full (prior attempt still executing)
    [[nodiscard]] bool attemptTrade(
        const arbitrage::strategy::TriangularOpportunity& opportunity,
        const arbitrage::book::CrossRateSnapshot&          snapshot) noexcept;

    // Drain completed attempt summaries from the result ring and update metrics.
    // Hot thread is the sole runtime consumer; owner may drain only after it joins.
    void processCompletedAttempts() noexcept;

    // Attach the exchange-rules guard.  Call before start().  Without one,
    // start() refuses to launch order execution and attemptTrade() returns false.
    void setRulesGuard(arbitrage::exchange::ExchangeRulesGuard* guard) noexcept;

    // True when no attempt is queued or executing (see OrderIoThread::isQuiescent).
    [[nodiscard]] bool isQuiescent() const noexcept;

    // Pin the order I/O thread to the given core and start processing.
    void start(int orderIoThreadCoreIndex) noexcept;

    // Signal the order I/O thread to stop, drain results, and join.
    void stop() noexcept;

    // -----------------------------------------------------------------------
    // Metrics — updated by processCompletedAttempts().  Final after stop().
    // -----------------------------------------------------------------------
    [[nodiscard]] uint64_t totalTradesAttempted() const noexcept;
    [[nodiscard]] uint64_t totalTradesCompleted() const noexcept;
    [[nodiscard]] uint64_t totalTradesUnwound()   const noexcept;
    [[nodiscard]] uint64_t totalTradesAborted()   const noexcept;
    [[nodiscard]] int64_t  realizedPnlUsdtTicks() const noexcept;

    // Direct access to the kill switch for signal-handler registration.
    [[nodiscard]] KillSwitch&       killSwitch()       noexcept;
    [[nodiscard]] const KillSwitch& killSwitch() const noexcept;

    // Phase 7: execution quality metrics (latency + slippage).
    [[nodiscard]] const ExecutionMetrics& executionMetrics() const noexcept;

private:
    const BinanceAuthenticator& authenticator_;

    // Emergency REST client: used exclusively by KillSwitch::executeEmergencyCancelAll().
    // Kept separate from the order client inside OrderIoThread to avoid contention.
    BinanceOrderRestClient emergencyOrderClient_;

    KillSwitch     killSwitch_;
    OrderIoThread  orderIoThread_;
    BalanceChecker balanceChecker_;
    ExecutionMetrics executionMetrics_;

    std::atomic<uint64_t> totalTradesAttempted_{ 0u };
    std::atomic<uint64_t> totalTradesCompleted_{ 0u };
    std::atomic<uint64_t> totalTradesUnwound_{ 0u };
    std::atomic<uint64_t> totalTradesAborted_{ 0u };
    std::atomic<int64_t>  realizedPnlUsdtTicks_{ 0 };

    // Trades-per-minute rate limiter (enforces KillSwitch::RiskLimits::maximumTradesPerMinute).
    uint32_t maximumTradesPerMinute_{ 0u };
    uint32_t tradesAttemptedThisMinute_{ 0u };
    std::chrono::steady_clock::time_point minuteWindowStart_{};

    // Aborted-position alert file: written when LegRiskStateMachine reaches Aborted.
    // Opened once in start(), closed in stop().
    int abortedAlertFd_{ -1 };

    arbitrage::exchange::ExchangeRulesGuard* rulesGuard_{ nullptr };
};

}  // namespace arbitrage::broker
