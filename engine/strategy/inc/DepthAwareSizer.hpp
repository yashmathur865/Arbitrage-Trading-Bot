#pragma once

// DepthAwareSizer.hpp — compute maximum tradeable notional from top-of-book depth.
//
// For each trade direction, the maximum notional (in USDT ticks) is the minimum
// of the three per-leg capacities at the best price level.  Executing through
// multiple levels would move prices against us, eroding the arbitrage edge.
//
// The result is also capped at kMaximumNotionalUsdtTicks to prevent accidental
// over-sizing during development.
//
// Returns 0 if any required leg has zero quantity (cannot execute).
// Implementation in DepthAwareSizer.cpp.

#include "book/inc/CrossRateSnapshot.hpp"
#include "exchange/inc/BinanceTypes.hpp"
#include "strategy/inc/TriangularOpportunity.hpp"

#include <cstdint>

namespace arbitrage::strategy {

// ---------------------------------------------------------------------------
class DepthAwareSizer
{
public:
    // Maximum notional cap during development: $100 expressed in USDT ticks.
    // kPriceFactor_BtcUsdt == 100 means $1 = 100 ticks, so $100 = 10,000 ticks.
    static constexpr int64_t kMaximumNotionalUsdtTicks =
        100LL * arbitrage::exchange::kPriceFactor_BtcUsdt;

    // Returns the maximum tradeable USDT notional (in USDT ticks) for the
    // given direction, constrained to what the best price level on each leg
    // can absorb and capped at kMaximumNotionalUsdtTicks.
    //
    // Returns 0 if any required leg has zero quantity.
    [[nodiscard]] static int64_t computeMaxNotionalUsdtTicks(
        const arbitrage::book::CrossRateSnapshot& snapshot,
        TradeDirection                             direction) noexcept;
};

}  // namespace arbitrage::strategy
