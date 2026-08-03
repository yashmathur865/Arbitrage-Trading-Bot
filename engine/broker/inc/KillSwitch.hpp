#pragma once

// KillSwitch.hpp — the most important safety component in the live broker.
//
// Three triggers:
//   1. Software: hot thread SIGINT/SIGTERM → triggerKillSwitch()
//   2. Risk limit: inventory or drawdown threshold breached (auto-triggers)
//   3. Python watchdog: detects heartbeat staleness, calls cancel-all via REST
//      independently (the watchdog has its own API key for redundancy)
//
// The C++ engine writes /tmp/arbitrage_heartbeat.bin every 100ms so the Python
// watchdog can detect crashes even if the kill switch itself is broken.
//
// Thread-safety: isTriggered_ is std::atomic<bool> so triggerKillSwitch() is
// safe to call from signal handlers or concurrent threads.
// updateInventory() is called from the order I/O thread only — no extra locking.
//
// Implementation in KillSwitch.cpp.

#include "broker/inc/BinanceOrderRestClient.hpp"
#include "exchange/inc/BinanceTypes.hpp"

#include <atomic>
#include <cstdint>

namespace arbitrage::broker {

// ---------------------------------------------------------------------------
class KillSwitch
{
public:
    struct RiskLimits
    {
        // Maximum absolute ETH inventory (lots) at any moment.
        // 0 = trading allowed only when net ETH inventory is exactly zero.
        int64_t maximumEthInventoryLots{ 100'000LL };   // 10 ETH default

        // Maximum absolute BTC inventory (lots) at any moment.
        int64_t maximumBtcInventoryLots{ 1'000'000LL }; // 10 BTC default

        // Maximum cumulative loss (USDT ticks) before trading is stopped.
        // Trigger fires when cumulativePnl < -maximumDrawdownUsdtTicks.
        // 0 = no drawdown limit.
        int64_t maximumDrawdownUsdtTicks{ 0 };

        // Maximum trades per minute (0 = unlimited).
        uint32_t maximumTradesPerMinute{ 6u };
    };

    // orderClient may be nullptr (used in unit tests where no REST calls are made).
    KillSwitch(BinanceOrderRestClient* orderClient,
               const RiskLimits&       limits);

    // Called by the hot thread and OrderIoThread before any trade attempt.
    // Lock-free: single atomic load.
    [[nodiscard]] bool isTradingAllowed() const noexcept;

    // Called by OrderIoThread after each fill to update position and PnL.
    // A positive deltaLots means we bought the base asset of symbolId.
    // A negative deltaLots means we sold it.
    // pnlUsdtTicks: signed change in realized PnL (negative = loss).
    void updateInventory(arbitrage::exchange::SymbolId symbolId,
                         int64_t                        deltaLots,
                         int64_t                        pnlUsdtTicks) noexcept;

    // Emergency stop: cancel ALL open orders on all three symbols via REST.
    // Blocks until cancel confirmations received (or timeout).
    // Sets isTriggered() = true.
    void executeEmergencyCancelAll() noexcept;

    // Trigger the kill switch immediately.  Safe to call from a signal handler.
    void triggerKillSwitch() noexcept;

    [[nodiscard]] bool isTriggered() const noexcept;

    // Write Unix timestamp (ms) to /tmp/arbitrage_heartbeat.bin.
    // Call every 100ms from the engine's main loop.
    // The Python watchdog reads this to detect crashes.
    void writeHeartbeat() const noexcept;

    // Called at destruction to close the heartbeat file descriptor.
    ~KillSwitch() noexcept;

    // -----------------------------------------------------------------------
    // Inventory / PnL accessors (valid after stop())
    // -----------------------------------------------------------------------
    [[nodiscard]] int64_t ethInventoryLots()     const noexcept;
    [[nodiscard]] int64_t btcInventoryLots()     const noexcept;
    [[nodiscard]] int64_t cumulativePnlUsdtTicks() const noexcept;

private:
    BinanceOrderRestClient* orderClient_;  // may be nullptr (offline testing)
    RiskLimits              limits_;

    // Atomic flag: written by signal handlers and any thread; read by hot thread.
    std::atomic<bool> isTriggered_{ false };

    // Persistent heartbeat file descriptor — opened once at construction,
    // written with pwrite() every 100ms, closed at destruction.
    // Never closed and reopened on the hot path.
    int heartbeatFd_{ -1 };

    // These are written by the order I/O thread only — no atomics needed.
    int64_t ethInventoryLots_{ 0 };
    int64_t btcInventoryLots_{ 0 };
    int64_t cumulativePnlUsdtTicks_{ 0 };

    void checkRiskLimitsAndTriggerIfBreached() noexcept;
};

}  // namespace arbitrage::broker
