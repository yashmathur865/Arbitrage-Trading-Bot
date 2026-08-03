#include "simulation/inc/PnLTracker.hpp"

#include <algorithm>

namespace arbitrage::simulation {

// ---------------------------------------------------------------------------
// recordFill
// ---------------------------------------------------------------------------

void PnLTracker::recordFill(const SimulatedTriangularFill& fill) noexcept
{
    if (fill.status == FillStatus::Missed)
    {
        ++totalMissed_;
        return;
    }

    // -----------------------------------------------------------------------
    // Filled fill: update all counters.
    // -----------------------------------------------------------------------
    totalNotionalDeployedUsdtTicks_ += static_cast<uint64_t>(fill.notionalUsdtTicks);

    if (fill.netPnlBasisPoints > 0)
        ++totalWins_;
    else
        ++totalLosses_;

    // Best / worst single fill.
    // On the first fill, both are initialized from that fill's value so that
    // "all-wins" still reports a correct worst and "all-losses" reports a
    // correct best.  Initializing to 0 would cause worstFill to remain 0
    // even when every fill was profitable, which is misleading.
    if (totalFills_ == 0u)
    {
        bestFillNetBasisPoints_  = fill.netPnlBasisPoints;
        worstFillNetBasisPoints_ = fill.netPnlBasisPoints;
    }
    else
    {
        if (fill.netPnlBasisPoints > bestFillNetBasisPoints_)
            bestFillNetBasisPoints_ = fill.netPnlBasisPoints;
        if (fill.netPnlBasisPoints < worstFillNetBasisPoints_)
            worstFillNetBasisPoints_ = fill.netPnlBasisPoints;
    }

    ++totalFills_;

    // Cumulative PnL.
    cumulativePnlUsdtTicks_ += fill.netPnlUsdtTicks;

    // Drawdown: peak-to-trough.
    //   After adding PnL: update the running peak, then measure current drawdown.
    if (cumulativePnlUsdtTicks_ > peakCumulativePnlUsdtTicks_)
    {
        peakCumulativePnlUsdtTicks_ = cumulativePnlUsdtTicks_;
    }
    const int64_t currentDrawdown =
        peakCumulativePnlUsdtTicks_ - cumulativePnlUsdtTicks_;

    if (currentDrawdown > maximumDrawdownUsdtTicks_)
    {
        maximumDrawdownUsdtTicks_ = currentDrawdown;
    }
}

// ---------------------------------------------------------------------------
// reset
// ---------------------------------------------------------------------------

void PnLTracker::reset() noexcept
{
    totalFills_                      = 0u;
    totalWins_                       = 0u;
    totalLosses_                     = 0u;
    totalMissed_                     = 0u;
    cumulativePnlUsdtTicks_          = 0;
    totalNotionalDeployedUsdtTicks_  = 0u;
    peakCumulativePnlUsdtTicks_      = 0;
    maximumDrawdownUsdtTicks_        = 0;
    bestFillNetBasisPoints_          = 0;
    worstFillNetBasisPoints_         = 0;
}

}  // namespace arbitrage::simulation
