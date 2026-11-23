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
    // Development cap on the notional of one trade, in whole USDT.
    static constexpr int64_t kMaximumNotionalUsdt = 100;

    // The same cap in USDT ticks of the active precision table.
    [[nodiscard]] static int64_t maximumNotionalUsdtTicks() noexcept;

    // Returns the maximum tradeable USDT notional (in USDT ticks) for the
    // given direction, constrained to what the best price level on each leg
    // can absorb and capped at maximumNotionalUsdtTicks().
    //
    // Returns 0 if any required leg has zero quantity.
    [[nodiscard]] static int64_t computeMaxNotionalUsdtTicks(
        const arbitrage::book::CrossRateSnapshot& snapshot,
        TradeDirection                             direction) noexcept;
};

}  // namespace arbitrage::strategy
