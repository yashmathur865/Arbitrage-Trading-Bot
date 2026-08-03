#include "broker/inc/StartupSafety.hpp"
#include "exchange/inc/BinanceTypes.hpp"

#include <cstdio>
#include <ctime>

namespace arbitrage::broker {

using namespace arbitrage::exchange;

// ---------------------------------------------------------------------------
StartupSafetyResult runStartupSafety(BinanceOrderRestClient& orderClient) noexcept
{
    StartupSafetyResult result;

    std::puts("[StartupSafety] Cancelling all open orders before trading begins...");

    // BTCUSDT
    result.btcUsdtCancelCount = orderClient.cancelAllOrders(SymbolId::BtcUsdt);
    // ETHUSDT
    result.ethUsdtCancelCount = orderClient.cancelAllOrders(SymbolId::EthUsdt);
    // ETHBTC
    result.ethBtcCancelCount  = orderClient.cancelAllOrders(SymbolId::EthBtc);

    const uint32_t totalCancelled =
        result.btcUsdtCancelCount +
        result.ethUsdtCancelCount +
        result.ethBtcCancelCount;

    result.hadOrphanedOrders = (totalCancelled > 0u);

    if (result.hadOrphanedOrders)
    {
        std::fprintf(stderr,
                     "[StartupSafety] WARNING: %u orphaned order(s) cancelled "
                     "(BTCUSDT=%u ETHUSDT=%u ETHBTC=%u) — likely a crash on the previous run.\n",
                     totalCancelled,
                     result.btcUsdtCancelCount,
                     result.ethUsdtCancelCount,
                     result.ethBtcCancelCount);
    }
    else
    {
        std::puts("[StartupSafety] Clean startup — no orphaned orders found.");
    }

    result.success = true;
    return result;
}

}  // namespace arbitrage::broker
