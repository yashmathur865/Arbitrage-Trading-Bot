#include "strategy/inc/StrategyEngine.hpp"

#include "strategy/inc/CrossRateCalculator.hpp"
#include "strategy/inc/DepthAwareSizer.hpp"
#include "strategy/inc/FeeConstants.hpp"

namespace arbitrage::strategy {

// ---------------------------------------------------------------------------
// File-local helper — shared by both direction branches.
// ---------------------------------------------------------------------------

namespace {

[[nodiscard]] TriangularOpportunity buildOpportunity(
    const arbitrage::book::CrossRateSnapshot& snapshot,
    TradeDirection                             direction,
    int64_t                                    bestRatio) noexcept
{
    const int64_t maximumNotionalUsdtTicks =
        DepthAwareSizer::computeMaxNotionalUsdtTicks(snapshot, direction);

    if (maximumNotionalUsdtTicks == 0)
    {
        return TriangularOpportunity{};
    }

    const int64_t grossRatioExcess = bestRatio - kCrossRatePrecision;

    // kFeeThresholdExcess is a constexpr constant (= 3,000,000) — no runtime
    // computation.  netProfitBasisPoints rounds down (integer division).
    const int64_t netProfitBasisPoints =
        (grossRatioExcess - kFeeThresholdExcess) * 10'000LL / kCrossRatePrecision;

    TriangularOpportunity opportunity{};
    opportunity.direction                = direction;
    opportunity.grossRatioExcess         = grossRatioExcess;
    opportunity.netProfitBasisPoints     = netProfitBasisPoints;
    opportunity.maximumNotionalUsdtTicks = maximumNotionalUsdtTicks;
    opportunity.captureTimestampTicks    = snapshot.captureTimestampTicks;
    return opportunity;
}

}  // namespace

// ---------------------------------------------------------------------------
// StrategyEngine::evaluate
// ---------------------------------------------------------------------------

TriangularOpportunity StrategyEngine::evaluate(
    const arbitrage::book::CrossRateSnapshot& snapshot) const noexcept
{
    // Guard: never act on a partial or unsynchronized book.
    if (!snapshot.allSymbolsSynchronized)
    {
        return TriangularOpportunity{};
    }

    // Evaluate Direction A first.  If it is profitable, return immediately —
    // Direction B does not need to be computed.
    //
    // Rationale: both directions simultaneously profitable would require the
    // ETHBTC bid to exceed the ETHBTC ask (bid > ask), which is impossible in
    // a functioning market.  The early-exit halves the average computation on
    // the 99.9 % of ticks where no arbitrage exists.
    const int64_t ratioA = CrossRateCalculator::computeDirectionARatio(snapshot);
    if (ratioA >= kMinimumProfitableRatio)
    {
        return buildOpportunity(snapshot, TradeDirection::AToB, ratioA);
    }

    const int64_t ratioB = CrossRateCalculator::computeDirectionBRatio(snapshot);
    if (ratioB >= kMinimumProfitableRatio)
    {
        return buildOpportunity(snapshot, TradeDirection::BToA, ratioB);
    }

    return TriangularOpportunity{};
}

}  // namespace arbitrage::strategy
