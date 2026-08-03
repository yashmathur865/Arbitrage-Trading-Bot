#pragma once

// PnLTracker.hpp — accumulates SimulatedTriangularFill results into running statistics.
//
// Tracks: fill counts (wins / losses / missed), cumulative PnL, peak-to-trough
// drawdown, and best/worst single fill.
//
// "Wins": status == Filled AND netPnlBasisPoints > 0.
// "Losses": status == Filled AND netPnlBasisPoints <= 0 (includes break-even).
// "Missed": status == Missed (zero liquidity at fill time).
//
// totalFills() == totalWins() + totalLosses()   (Missed not counted).
//
// Implementation in PnLTracker.cpp.

#include "simulation/inc/SimulatedFill.hpp"

#include <cstdint>

namespace arbitrage::simulation {

// ---------------------------------------------------------------------------
class PnLTracker
{
public:
    // Incorporate one fill result.  Missed fills increment totalMissed only.
    void recordFill(const SimulatedTriangularFill& fill) noexcept;

    // Reset all counters to zero.
    void reset() noexcept;

    // -----------------------------------------------------------------------
    // Accessors — valid at any time.
    // -----------------------------------------------------------------------

    // Total executed (Filled) fills.  Missed fills are excluded.
    [[nodiscard]] uint64_t totalFills()   const noexcept { return totalFills_;   }
    [[nodiscard]] uint64_t totalWins()    const noexcept { return totalWins_;    }
    [[nodiscard]] uint64_t totalLosses()  const noexcept { return totalLosses_;  }
    [[nodiscard]] uint64_t totalMissed()  const noexcept { return totalMissed_;  }

    // Sum of netPnlUsdtTicks across all Filled fills (signed).
    [[nodiscard]] int64_t cumulativePnlUsdtTicks()  const noexcept
    {
        return cumulativePnlUsdtTicks_;
    }

    // Sum of notionalUsdtTicks across all Filled fills.
    [[nodiscard]] uint64_t totalNotionalDeployedUsdtTicks() const noexcept
    {
        return totalNotionalDeployedUsdtTicks_;
    }

    // Peak-to-trough drawdown in USDT ticks: max(peak - cumulative) observed.
    [[nodiscard]] int64_t maximumDrawdownUsdtTicks() const noexcept
    {
        return maximumDrawdownUsdtTicks_;
    }

    // Best single-fill netPnlBasisPoints seen.  0 if no fills recorded.
    [[nodiscard]] int64_t bestFillNetBasisPoints()  const noexcept
    {
        return bestFillNetBasisPoints_;
    }

    // Worst single-fill netPnlBasisPoints seen.  0 if no fills recorded.
    [[nodiscard]] int64_t worstFillNetBasisPoints() const noexcept
    {
        return worstFillNetBasisPoints_;
    }

private:
    uint64_t totalFills_{ 0u };
    uint64_t totalWins_{ 0u };
    uint64_t totalLosses_{ 0u };
    uint64_t totalMissed_{ 0u };

    int64_t  cumulativePnlUsdtTicks_{ 0 };
    uint64_t totalNotionalDeployedUsdtTicks_{ 0u };

    // Drawdown tracking: peak is the highest cumulative PnL seen so far.
    int64_t  peakCumulativePnlUsdtTicks_{ 0 };
    int64_t  maximumDrawdownUsdtTicks_{ 0 };

    // Best/worst single fill (initialized to 0; see PnLTracker.cpp for semantics).
    int64_t  bestFillNetBasisPoints_{ 0 };
    int64_t  worstFillNetBasisPoints_{ 0 };
};

}  // namespace arbitrage::simulation
