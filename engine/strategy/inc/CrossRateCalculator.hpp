#pragma once

// CrossRateCalculator.hpp — fixed-point triangular cross-rate computation.
//
// Computes the gross ratio for both triangle directions using integer tick
// prices from a CrossRateSnapshot.  Uses __int128 for intermediate products
// that would overflow int64_t before the final division.
//
// Returns values on the kCrossRatePrecision scale:
//   return == kCrossRatePrecision   → exactly parity (no profit, no loss)
//   return >  kCrossRatePrecision   → above parity (potential profit)
//   return == 0                     → invalid snapshot (any required price is zero)
//
// Both methods are pure functions with no side effects.  Implementation in
// CrossRateCalculator.cpp.

#include "book/inc/CrossRateSnapshot.hpp"
#include "strategy/inc/FeeConstants.hpp"

#include <cstdint>

namespace arbitrage::strategy {

// ---------------------------------------------------------------------------
class CrossRateCalculator
{
public:
    // Direction A: USDT → ETH → BTC → USDT
    //
    // Gross ratio = (ethBtcBid × btcUsdtBid) / ethUsdtAsk
    //             = (ethBtcBid_ticks / kPriceFactor_EthBtc
    //                × btcUsdtBid_ticks / kPriceFactor_BtcUsdt)
    //               / (ethUsdtAsk_ticks / kPriceFactor_EthUsdt)
    //
    // Profitable when ratio > kMinimumProfitableRatio.
    // Returns 0 if any required price tick is zero.
    [[nodiscard]] static int64_t computeDirectionARatio(
        const arbitrage::book::CrossRateSnapshot& snapshot) noexcept;

    // Direction B: BTC → ETH → USDT → BTC
    //
    // Gross ratio = ethUsdtBid / (ethBtcAsk × btcUsdtAsk)
    //             = (ethUsdtBid_ticks / kPriceFactor_EthUsdt)
    //               / (ethBtcAsk_ticks / kPriceFactor_EthBtc
    //                  × btcUsdtAsk_ticks / kPriceFactor_BtcUsdt)
    //
    // Profitable when ratio > kMinimumProfitableRatio.
    // Returns 0 if any required price tick is zero.
    [[nodiscard]] static int64_t computeDirectionBRatio(
        const arbitrage::book::CrossRateSnapshot& snapshot) noexcept;
};

}  // namespace arbitrage::strategy
