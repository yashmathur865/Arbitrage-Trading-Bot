#include "strategy/inc/CrossRateCalculator.hpp"

#include "exchange/inc/PrecisionTable.hpp"
#include "strategy/inc/FeeConstants.hpp"

#include <cstdint>

namespace arbitrage::strategy {

using namespace arbitrage::exchange;
using namespace arbitrage::book;

namespace {

// numerator / denominator, taking the cheaper __int128 / int64_t path when the
// denominator fits (the common case, and the only one at today's scales).
[[nodiscard]] int64_t divideRatio(__int128 numerator, __int128 denominator) noexcept
{
    constexpr __int128 kInt64Max = INT64_MAX;
    const __int128 quotient = (denominator <= kInt64Max)
        ? numerator / static_cast<int64_t>(denominator)
        : numerator / denominator;
    return quotient > kInt64Max ? INT64_MAX : static_cast<int64_t>(quotient);
}

}  // namespace

// ---------------------------------------------------------------------------
// Direction A: USDT → ETH → BTC → USDT
//
//   ratio_A = (P_EBbid × P_BUbid) / P_EUask
//
// In ticks, with U = USDT price scale (shared by BTCUSDT and ETHUSDT) and
// Q = ETHBTC price scale:
//
//   ratio_A × kCrossRatePrecision
//     = (ethBtcBid × btcUsdtBid × U × kP) / (Q × U × ethUsdtAsk)
//     = ethBtcBid × btcUsdtBid × (kP / Q) / ethUsdtAsk          — U cancels exactly
//
// kP / Q is an exact integer because Q is a power of ten no larger than 10^8
// and kP = 10^9.  The product reaches ~10^25 and needs __int128.
// ---------------------------------------------------------------------------

int64_t CrossRateCalculator::computeDirectionARatio(
    const CrossRateSnapshot& snapshot) noexcept
{
    // Guard: zero price means invalid snapshot or empty book side.
    if (snapshot.ethBtcBestBidPriceTicks  == 0 ||
        snapshot.btcUsdtBestBidPriceTicks == 0 ||
        snapshot.ethUsdtBestAskPriceTicks == 0)
    {
        return 0;
    }

    const int64_t ethBtcPriceScale = precision().ethBtcPrice;
    const __int128 numerator =
        static_cast<__int128>(snapshot.ethBtcBestBidPriceTicks) *
        snapshot.btcUsdtBestBidPriceTicks *
        (kCrossRatePrecision / ethBtcPriceScale);

    return divideRatio(numerator, snapshot.ethUsdtBestAskPriceTicks);
}

// ---------------------------------------------------------------------------
// Direction B: BTC → ETH → USDT → BTC
//
//   ratio_B = P_EUbid / (P_EBask × P_BUask)
//
// In ticks:
//
//   ratio_B × kCrossRatePrecision
//     = (ethUsdtBid × Q × U × kP) / (U × ethBtcAsk × btcUsdtAsk)
//     = ethUsdtBid × (Q × kP) / (ethBtcAsk × btcUsdtAsk)        — U cancels exactly
// ---------------------------------------------------------------------------

int64_t CrossRateCalculator::computeDirectionBRatio(
    const CrossRateSnapshot& snapshot) noexcept
{
    if (snapshot.ethUsdtBestBidPriceTicks == 0 ||
        snapshot.ethBtcBestAskPriceTicks  == 0 ||
        snapshot.btcUsdtBestAskPriceTicks == 0)
    {
        return 0;
    }

    const int64_t ethBtcPriceScale = precision().ethBtcPrice;
    const __int128 numerator =
        static_cast<__int128>(snapshot.ethUsdtBestBidPriceTicks) *
        ethBtcPriceScale *
        kCrossRatePrecision;

    const __int128 denominator =
        static_cast<__int128>(snapshot.ethBtcBestAskPriceTicks) *
        snapshot.btcUsdtBestAskPriceTicks;

    return divideRatio(numerator, denominator);
}

}  // namespace arbitrage::strategy
