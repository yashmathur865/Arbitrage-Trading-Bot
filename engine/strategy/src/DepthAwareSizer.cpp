#include "strategy/inc/DepthAwareSizer.hpp"

#include "exchange/inc/PrecisionTable.hpp"

#include <algorithm>
#include <cstdint>

namespace arbitrage::strategy {

using namespace arbitrage::exchange;
using namespace arbitrage::book;

namespace {

[[nodiscard]] int64_t clampToInt64(__int128 value) noexcept
{
    return value > INT64_MAX ? INT64_MAX : static_cast<int64_t>(value);
}

// USDT-tick capacity of a USDT-quoted symbol at its best level:
//
//   capacity = quantityLots × priceTicks / quantityFactor
//
// priceTicks are USDT ticks (scale U), so the result is already in USDT ticks.
// The product is formed in __int128: finer scales can exceed int64_t.
[[nodiscard]] int64_t usdtPairCapacityUsdtTicks(
    int64_t quantityLots,
    int64_t priceTicks,
    int64_t quantityFactor) noexcept
{
    if (quantityLots == 0 || priceTicks == 0)
        return 0;

    return clampToInt64(
        static_cast<__int128>(quantityLots) * priceTicks / quantityFactor);
}

// USDT-tick capacity of the ETHBTC side, converting BTC to USDT:
//
//   capacity = (ethBtcQty / E) × (ethBtcPrice / Q) × (btcUsdtPrice / U) × U
//            = ethBtcQty × ethBtcPrice × btcUsdtPrice / (E × Q)
//
// with E = ETH lot scale and Q = ETHBTC price scale.
[[nodiscard]] int64_t ethBtcCapacityUsdtTicks(
    int64_t ethBtcQuantityLots,
    int64_t ethBtcPriceTicks,
    int64_t btcUsdtPriceTicks,
    int64_t ethLotScale,
    int64_t ethBtcPriceScale) noexcept
{
    if (ethBtcQuantityLots == 0 || ethBtcPriceTicks == 0 || btcUsdtPriceTicks == 0)
        return 0;

    const __int128 numerator =
        static_cast<__int128>(ethBtcQuantityLots) *
        ethBtcPriceTicks *
        btcUsdtPriceTicks;

    const __int128 denominator =
        static_cast<__int128>(ethLotScale) * ethBtcPriceScale;

    return clampToInt64(numerator / denominator);
}

}  // namespace

// ---------------------------------------------------------------------------
// computeMaxNotionalUsdtTicks
// ---------------------------------------------------------------------------

int64_t DepthAwareSizer::maximumNotionalUsdtTicks() noexcept
{
    return kMaximumNotionalUsdt * precision().usdt;
}

int64_t DepthAwareSizer::computeMaxNotionalUsdtTicks(
    const CrossRateSnapshot& snapshot,
    TradeDirection            direction) noexcept
{
    const PrecisionTable& scales = precision();

    int64_t capacityLeg1 = 0;
    int64_t capacityLeg2 = 0;
    int64_t capacityLeg3 = 0;

    if (direction == TradeDirection::AToB)
    {
        // Leg 1: buy  ETH  with USDT at ETHUSDT ask
        capacityLeg1 = usdtPairCapacityUsdtTicks(
            snapshot.ethUsdtBestAskQuantityLots,
            snapshot.ethUsdtBestAskPriceTicks,
            scales.ethLot);

        // Leg 2: sell ETH  for  BTC  at ETHBTC bid (express BTC capacity as USDT)
        capacityLeg2 = ethBtcCapacityUsdtTicks(
            snapshot.ethBtcBestBidQuantityLots,
            snapshot.ethBtcBestBidPriceTicks,
            snapshot.btcUsdtBestBidPriceTicks,
            scales.ethLot, scales.ethBtcPrice);

        // Leg 3: sell BTC  for  USDT at BTCUSDT bid
        capacityLeg3 = usdtPairCapacityUsdtTicks(
            snapshot.btcUsdtBestBidQuantityLots,
            snapshot.btcUsdtBestBidPriceTicks,
            scales.btcLot);
    }
    else if (direction == TradeDirection::BToA)
    {
        // Leg 1: buy  ETH  with BTC  at ETHBTC ask (express BTC cost as USDT)
        capacityLeg1 = ethBtcCapacityUsdtTicks(
            snapshot.ethBtcBestAskQuantityLots,
            snapshot.ethBtcBestAskPriceTicks,
            snapshot.btcUsdtBestAskPriceTicks,
            scales.ethLot, scales.ethBtcPrice);

        // Leg 2: sell ETH  for  USDT at ETHUSDT bid
        capacityLeg2 = usdtPairCapacityUsdtTicks(
            snapshot.ethUsdtBestBidQuantityLots,
            snapshot.ethUsdtBestBidPriceTicks,
            scales.ethLot);

        // Leg 3: buy  BTC  with USDT at BTCUSDT ask (sell USDT for BTC)
        capacityLeg3 = usdtPairCapacityUsdtTicks(
            snapshot.btcUsdtBestAskQuantityLots,
            snapshot.btcUsdtBestAskPriceTicks,
            scales.btcLot);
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

    return std::min(bottleneckCapacity, maximumNotionalUsdtTicks());
}

}  // namespace arbitrage::strategy
