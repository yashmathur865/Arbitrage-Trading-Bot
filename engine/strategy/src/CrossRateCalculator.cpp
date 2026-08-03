#include "strategy/inc/CrossRateCalculator.hpp"

#include "exchange/inc/BinanceTypes.hpp"

namespace arbitrage::strategy {

using namespace arbitrage::exchange;
using namespace arbitrage::book;

// ---------------------------------------------------------------------------
// Direction A: USDT → ETH → BTC → USDT
//
// Net USDT ratio = (P_EBbid × P_BUbid) / P_EUask
//
// In ticks:
//   ratio_A × kCrossRatePrecision
//     = (ethBtcBid_ticks × btcUsdtBid_ticks × kPriceFactor_EthUsdt × kCrossRatePrecision)
//       / (kPriceFactor_EthBtc × kPriceFactor_BtcUsdt × ethUsdtAsk_ticks)
//
// Overflow: numerator reaches up to ~2×10^25 — requires __int128.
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

    // Pre-cancel constant factors before promoting to __int128:
    //   original: num = ethBtcBid × btcUsdtBid × kF_EU(100) × kP(10^9)
    //             den = kF_EB(10^6) × kF_BU(100) × ethUsdtAsk
    //   cancel 10^8 from both sides → multiplier = 1,000 (= 10^11 / 10^8)
    //
    // Denominator is now a plain int64_t (max ~10^7), enabling the compiler
    // to emit __int128 / int64_t rather than __int128 / __int128 (saves ~10–15 cycles).
    const __int128 numerator =
        static_cast<__int128>(snapshot.ethBtcBestBidPriceTicks) *
        snapshot.btcUsdtBestBidPriceTicks *
        1'000LL;  // = (kF_EU × kCrossRatePrecision) / (kF_EB × kF_BU)

    const int64_t denominator = snapshot.ethUsdtBestAskPriceTicks;

    return static_cast<int64_t>(numerator / denominator);
}

// ---------------------------------------------------------------------------
// Direction B: BTC → ETH → USDT → BTC
//
// Net BTC ratio = P_EUbid / (P_EBack × P_BUask)
//
// In ticks:
//   ratio_B × kCrossRatePrecision
//     = (ethUsdtBid_ticks × kPriceFactor_EthBtc × kPriceFactor_BtcUsdt × kCrossRatePrecision)
//       / (kPriceFactor_EthUsdt × ethBtcAsk_ticks × btcUsdtAsk_ticks)
//
// Overflow: numerator reaches up to ~5×10^25 — requires __int128.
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

    // Pre-cancel constant factors:
    //   original: num = ethUsdtBid × kF_EB(10^6) × kF_BU(100) × kP(10^9)
    //             den = kF_EU(100) × ethBtcAsk × btcUsdtAsk
    //   cancel 100 from both sides → multiplier = kF_EB × kP = 10^15
    //
    // Denominator = ethBtcAsk × btcUsdtAsk — fits in int64_t (max ~2×10^12).
    const __int128 numerator =
        static_cast<__int128>(snapshot.ethUsdtBestBidPriceTicks) *
        kPriceFactor_EthBtc *
        kCrossRatePrecision;  // = 10^6 × 10^9 = 10^15 (after canceling kF_BU/kF_EU)

    const int64_t denominator =
        snapshot.ethBtcBestAskPriceTicks *
        snapshot.btcUsdtBestAskPriceTicks;

    return static_cast<int64_t>(numerator / denominator);
}

}  // namespace arbitrage::strategy
