#include "simulation/inc/FillSimulator.hpp"

#include "strategy/inc/CrossRateCalculator.hpp"
#include "strategy/inc/DepthAwareSizer.hpp"
#include "strategy/inc/FeeConstants.hpp"

#include <algorithm>

namespace arbitrage::simulation {

using namespace arbitrage::strategy;
using namespace arbitrage::book;

// ---------------------------------------------------------------------------
// FillSimulator::simulate
//
// PnL formula (all fixed-point, no float):
//
//   fill_ratio = CrossRateCalculator::compute<Direction>Ratio(fillSnapshot)
//
//   pnlUsdtTicks     = (fill_ratio - kCrossRatePrecision)
//                      × notional / kCrossRatePrecision
//
//   feeCostUsdtTicks = notional × kThreeLegFeeBasisPoints / 10000
//
//   netPnlUsdtTicks  = pnlUsdtTicks - feeCostUsdtTicks
//
//   netPnlBasisPoints = netPnlUsdtTicks × 10000 / notional
//
// With 0-frame latency and the same snapshot at signal and fill time, this
// yields the same netPnlBasisPoints as TriangularOpportunity::netProfitBasisPoints.
//
// Overflow bounds (notional ≤ kMaximumNotionalUsdtTicks = 10,000 ticks):
//   (fill_ratio - kCrossRatePrecision) ≤ ~10^9 (100% move, impossible in practice)
//   × notional ≤ 10^4
//   = 10^13 — comfortably within int64_t (max 9.22×10^18).
// ---------------------------------------------------------------------------

SimulatedTriangularFill FillSimulator::simulate(
    const TriangularOpportunity& signal,
    const CrossRateSnapshot&     fillSnapshot,
    uint32_t                     signalFrameIndex,
    uint32_t                     fillFrameIndex) noexcept
{
    const int64_t signalRatioPrecision =
        signal.grossRatioExcess + kCrossRatePrecision;

    // Helper: populate a Missed result with the signal context preserved.
    const auto makeMissed = [&]() noexcept -> SimulatedTriangularFill
    {
        SimulatedTriangularFill missedFill{};
        missedFill.status                = FillStatus::Missed;
        missedFill.direction             = signal.direction;
        missedFill.notionalUsdtTicks     = signal.maximumNotionalUsdtTicks;
        missedFill.signalRatioPrecision  = signalRatioPrecision;
        missedFill.signalFrameIndex      = signalFrameIndex;
        missedFill.fillFrameIndex        = fillFrameIndex;
        return missedFill;
    };

    // -----------------------------------------------------------------------
    // 1. Guard: unsynchronized fill-time book.
    //    If the book was not synchronized when our order arrived (e.g., a
    //    packet loss during the latency window), we cannot fill reliably.
    // -----------------------------------------------------------------------
    if (!fillSnapshot.allSymbolsSynchronized)
    {
        return makeMissed();
    }

    // -----------------------------------------------------------------------
    // 2. Check fill-time liquidity via DepthAwareSizer.
    //    Cap the fill notional at the available depth — attempting $100 against
    //    $1 of top-of-book depth would walk the book in a real market.
    // -----------------------------------------------------------------------
    const int64_t fillTimeSizerCapacity =
        DepthAwareSizer::computeMaxNotionalUsdtTicks(fillSnapshot, signal.direction);

    if (fillTimeSizerCapacity == 0)
    {
        return makeMissed();
    }

    // Fill at the lesser of signal notional and fill-time available depth.
    const int64_t notional =
        std::min(signal.maximumNotionalUsdtTicks, fillTimeSizerCapacity);

    // -----------------------------------------------------------------------
    // 3. Compute the actual fill ratio at fill time.
    // -----------------------------------------------------------------------
    const int64_t fillRatio =
        (signal.direction == TradeDirection::AToB)
        ? CrossRateCalculator::computeDirectionARatio(fillSnapshot)
        : CrossRateCalculator::computeDirectionBRatio(fillSnapshot);

    // -----------------------------------------------------------------------
    // 4. Compute signed PnL at fill-time prices.
    // -----------------------------------------------------------------------
    const int64_t pnlUsdtTicks =
        (fillRatio - kCrossRatePrecision) * notional / kCrossRatePrecision;

    const int64_t feeCostUsdtTicks =
        notional * kThreeLegFeeBasisPoints / 10'000LL;

    const int64_t netPnlUsdtTicks = pnlUsdtTicks - feeCostUsdtTicks;

    const int64_t netPnlBasisPoints =
        (notional > 0) ? (netPnlUsdtTicks * 10'000LL / notional) : 0;

    // -----------------------------------------------------------------------
    // 5. Populate result.
    // -----------------------------------------------------------------------
    SimulatedTriangularFill fill{};
    fill.status                = FillStatus::Filled;
    fill.direction             = signal.direction;
    fill.notionalUsdtTicks     = notional;
    fill.signalRatioPrecision  = signalRatioPrecision;
    fill.fillRatioPrecision    = fillRatio;
    fill.netPnlUsdtTicks       = netPnlUsdtTicks;
    fill.netPnlBasisPoints     = netPnlBasisPoints;
    fill.signalFrameIndex      = signalFrameIndex;
    fill.fillFrameIndex        = fillFrameIndex;
    return fill;
}

}  // namespace arbitrage::simulation
