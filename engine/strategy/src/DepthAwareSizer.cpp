#include "strategy/inc/DepthAwareSizer.hpp"

#include "exchange/inc/BinanceTypes.hpp"

#include <algorithm>

namespace arbitrage::strategy {

using namespace arbitrage::exchange;
using namespace arbitrage::book;

namespace {

// Compute the USDT-tick capacity of the ETHUSDT side at the best level.
// Units: (quantityLots × priceTicks) / kQuantityFactor → USDT ticks.
// Since kPriceFactor_EthUsdt == kPriceFactor_BtcUsdt == 100, the factors cancel.
//
//   capacity = ethUsdtQuantityLots × ethUsdtPriceTicks / kQuantityFactor_EthUsdt
//
// Overflow: max 10,000,000 lots × 10,000,000 ticks / 10,000 = 10^10. Fits int64_t.
[[nodiscard]] int64_t ethUsdtCapacityUsdtTicks(
    int64_t quantityLots,
    int64_t priceTicks) noexcept
{
    if (quantityLots == 0 || priceTicks == 0)
        return 0;
    return (quantityLots * priceTicks) / kQuantityFactor_EthUsdt;
}

// Compute the USDT-tick capacity of the ETHBTC side by converting BTC → USDT.
//
//   capacity = (ethBtcQuantityLots / kQuantityFactor_EthBtc)
//              × (ethBtcPriceTicks / kPriceFactor_EthBtc)
//              × btcUsdtPriceTicks                          ← USD per BTC, in ticks
//
//   = ethBtcQuantityLots × ethBtcPriceTicks × btcUsdtPriceTicks
//     / (kQuantityFactor_EthBtc × kPriceFactor_EthBtc)
//
// Overflow: intermediate product can reach ~10^19 → __int128.
[[nodiscard]] int64_t ethBtcCapacityUsdtTicks(
    int64_t ethBtcQuantityLots,
    int64_t ethBtcPriceTicks,
    int64_t btcUsdtPriceTicks) noexcept
{
    if (ethBtcQuantityLots == 0 || ethBtcPriceTicks == 0 || btcUsdtPriceTicks == 0)
        return 0;

    const __int128 numerator =
        static_cast<__int128>(ethBtcQuantityLots) *
        ethBtcPriceTicks *
        btcUsdtPriceTicks;

    const __int128 denominator =
        static_cast<__int128>(kQuantityFactor_EthBtc) *
        kPriceFactor_EthBtc;

    return static_cast<int64_t>(numerator / denominator);
}

// Compute the USDT-tick capacity of the BTCUSDT side at the best level.
//
//   capacity = btcUsdtQuantityLots × btcUsdtPriceTicks / kQuantityFactor_BtcUsdt
//
// Overflow: max 1,000,000 lots × 10,000,000 ticks / 100,000 = 10^8. Fits int64_t.
[[nodiscard]] int64_t btcUsdtCapacityUsdtTicks(
    int64_t quantityLots,
    int64_t priceTicks) noexcept
{
    if (quantityLots == 0 || priceTicks == 0)
        return 0;
    return (quantityLots * priceTicks) / kQuantityFactor_BtcUsdt;
}

}  // namespace

// ---------------------------------------------------------------------------
// computeMaxNotionalUsdtTicks
// ---------------------------------------------------------------------------

int64_t DepthAwareSizer::computeMaxNotionalUsdtTicks(
    const CrossRateSnapshot& snapshot,
    TradeDirection            direction) noexcept
{
    int64_t capacityLeg1 = 0;
    int64_t capacityLeg2 = 0;
    int64_t capacityLeg3 = 0;

    if (direction == TradeDirection::AToB)
    {
        // Leg 1: buy  ETH  with USDT at ETHUSDT ask
        capacityLeg1 = ethUsdtCapacityUsdtTicks(
            snapshot.ethUsdtBestAskQuantityLots,
            snapshot.ethUsdtBestAskPriceTicks);

        // Leg 2: sell ETH  for  BTC  at ETHBTC bid (express BTC capacity as USDT)
        capacityLeg2 = ethBtcCapacityUsdtTicks(
            snapshot.ethBtcBestBidQuantityLots,
            snapshot.ethBtcBestBidPriceTicks,
            snapshot.btcUsdtBestBidPriceTicks);

        // Leg 3: sell BTC  for  USDT at BTCUSDT bid
        capacityLeg3 = btcUsdtCapacityUsdtTicks(
            snapshot.btcUsdtBestBidQuantityLots,
            snapshot.btcUsdtBestBidPriceTicks);
    }
    else if (direction == TradeDirection::BToA)
    {
        // Leg 1: buy  ETH  with BTC  at ETHBTC ask (express BTC cost as USDT)
        capacityLeg1 = ethBtcCapacityUsdtTicks(
            snapshot.ethBtcBestAskQuantityLots,
            snapshot.ethBtcBestAskPriceTicks,
            snapshot.btcUsdtBestAskPriceTicks);

        // Leg 2: sell ETH  for  USDT at ETHUSDT bid
        capacityLeg2 = ethUsdtCapacityUsdtTicks(
            snapshot.ethUsdtBestBidQuantityLots,
            snapshot.ethUsdtBestBidPriceTicks);

        // Leg 3: buy  BTC  with USDT at BTCUSDT ask (sell USDT for BTC)
        capacityLeg3 = btcUsdtCapacityUsdtTicks(
            snapshot.btcUsdtBestAskQuantityLots,
            snapshot.btcUsdtBestAskPriceTicks);
    }
    else
    {
        return 0;  // TradeDirection::None
    }

    // Any zero-capacity leg makes the entire trade impossible.
    if (capacityLeg1 == 0 || capacityLeg2 == 0 || capacityLeg3 == 0)
        return 0;

    const int64_t bottleneckCapacity =
        std::min({ capacityLeg1, capacityLeg2, capacityLeg3 });

    return std::min(bottleneckCapacity, kMaximumNotionalUsdtTicks);
}

}  // namespace arbitrage::strategy
