#pragma once

// StrategyEngine.hpp — combines CrossRateCalculator + DepthAwareSizer into a
// single inline hot-path call.
//
// evaluate() is a pure function: the same CrossRateSnapshot always produces the
// same TriangularOpportunity.  No mutable state, no heap allocation, no syscalls.
// This property makes replay-mode backtesting trivially correct — just feed the
// recorded snapshots through evaluate() and you get the exact signals the live
// engine would have seen.
//
// Implementation in StrategyEngine.cpp.

#include "book/inc/CrossRateSnapshot.hpp"
#include "strategy/inc/TriangularOpportunity.hpp"

namespace arbitrage::strategy {

// ---------------------------------------------------------------------------
class StrategyEngine
{
public:
    // Evaluates one CrossRateSnapshot and returns the best available
    // TriangularOpportunity (or a default-zero struct when there is none).
    //
    // Returns isProfitable() == false when:
    //   • snapshot.allSymbolsSynchronized == false  (book not ready)
    //   • both direction ratios are below kMinimumProfitableRatio (no edge)
    //   • the depth-aware size on the best direction is zero (no liquidity)
    [[nodiscard]] TriangularOpportunity evaluate(
        const arbitrage::book::CrossRateSnapshot& snapshot) const noexcept;
};

}  // namespace arbitrage::strategy
