#pragma once

// StartupSafety.hpp — defensive startup check before any live trading begins.
//
// Cancels all open orders on all three symbols and logs any found.
// A non-zero cancel count indicates a crash on the previous run left orphaned orders.
//
// If the exchange cannot be reached (cancelAllOrders returns LocalError), startup
// is ABORTED — the engine must not trade if it cannot communicate with the exchange.
//
// Implementation in StartupSafety.cpp.

#include "broker/inc/BinanceOrderRestClient.hpp"

#include <cstdint>

namespace arbitrage::broker {

// ---------------------------------------------------------------------------
struct StartupSafetyResult
{
    bool     success{ false };          // false = abort startup; do not allow trading
    uint32_t btcUsdtCancelCount{ 0u };
    uint32_t ethUsdtCancelCount{ 0u };
    uint32_t ethBtcCancelCount{ 0u };
    bool     hadOrphanedOrders{ false };
};

// Cancel all open orders on all three symbols.
// Logs results.  Returns success=false if the exchange is unreachable.
[[nodiscard]] StartupSafetyResult runStartupSafety(
    BinanceOrderRestClient& orderClient) noexcept;

}  // namespace arbitrage::broker
