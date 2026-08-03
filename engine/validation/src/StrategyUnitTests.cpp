#include <gtest/gtest.h>

#include "strategy/inc/FeeConstants.hpp"
#include "strategy/inc/TriangularOpportunity.hpp"

// StrategyUnitTests.cpp — GTest suite for Phase 3 strategy components.
//
// Sub-phases covered so far:
//   3.1 FeeConstants, TriangularOpportunity
//
// CrossRateCalculator, DepthAwareSizer, and StrategyEngine tests will be
// appended here in sub-phases 3.2–3.4.

using namespace arbitrage::strategy;

// ===========================================================================
// Sub-Phase 3.1 — FeeConstants
// ===========================================================================

TEST(FeeConstants, TakerFeePerLegIs10BasisPoints)
{
    EXPECT_EQ(kTakerFeePerLegBasisPoints, 10LL);
}

TEST(FeeConstants, ThreeLegFeeIs30BasisPoints)
{
    EXPECT_EQ(kThreeLegFeeBasisPoints, 30LL);
}

TEST(FeeConstants, CrossRatePrecisionIs1Billion)
{
    EXPECT_EQ(kCrossRatePrecision, 1'000'000'000LL);
}

TEST(FeeConstants, MinimumProfitableRatioIsExactly1003000000)
{
    // kCrossRatePrecision × 1.003 = 1,000,000,000 × 1.003 = 1,003,000,000
    EXPECT_EQ(kMinimumProfitableRatio, 1'003'000'000LL);
}

TEST(FeeConstants, MinimumProfitableRatioIsAboveParity)
{
    // Verified by static_assert in the header too; this makes the intent visible in GTest output.
    EXPECT_GT(kMinimumProfitableRatio, kCrossRatePrecision);
}

TEST(FeeConstants, ProfitThresholdAboveParityEquals30BasisPoints)
{
    // (kMinimumProfitableRatio - kCrossRatePrecision) × 10000 / kCrossRatePrecision == 30
    const int64_t excessAboveParity     = kMinimumProfitableRatio - kCrossRatePrecision;
    const int64_t impliedBasisPoints    = excessAboveParity * 10'000LL / kCrossRatePrecision;
    EXPECT_EQ(impliedBasisPoints, kThreeLegFeeBasisPoints);
}

// ===========================================================================
// Sub-Phase 3.1 — TriangularOpportunity
// ===========================================================================

TEST(TriangularOpportunity, DefaultConstructedIsNotProfitable)
{
    const TriangularOpportunity opportunity{};
    EXPECT_FALSE(opportunity.isProfitable());
}

TEST(TriangularOpportunity, DefaultConstructedDirectionIsNone)
{
    const TriangularOpportunity opportunity{};
    EXPECT_EQ(opportunity.direction, TradeDirection::None);
}

TEST(TriangularOpportunity, DefaultConstructedAllFieldsAreZero)
{
    const TriangularOpportunity opportunity{};
    EXPECT_EQ(opportunity.grossRatioExcess,         0LL);
    EXPECT_EQ(opportunity.netProfitBasisPoints,      0LL);
    EXPECT_EQ(opportunity.maximumNotionalUsdtTicks,  0LL);
    EXPECT_EQ(opportunity.captureTimestampTicks,     0u);
}

TEST(TriangularOpportunity, IsProfitableRequiresBothDirectionAndPositiveProfit)
{
    TriangularOpportunity opportunity{};

    // Direction set but zero profit → not profitable.
    opportunity.direction            = TradeDirection::AToB;
    opportunity.netProfitBasisPoints = 0;
    EXPECT_FALSE(opportunity.isProfitable());

    // Positive profit but direction None → not profitable.
    opportunity.direction            = TradeDirection::None;
    opportunity.netProfitBasisPoints = 5;
    EXPECT_FALSE(opportunity.isProfitable());

    // Both set → profitable.
    opportunity.direction            = TradeDirection::AToB;
    opportunity.netProfitBasisPoints = 5;
    EXPECT_TRUE(opportunity.isProfitable());
}

TEST(TriangularOpportunity, DirectionBToAAlsoMarksAsProfitable)
{
    TriangularOpportunity opportunity{};
    opportunity.direction            = TradeDirection::BToA;
    opportunity.netProfitBasisPoints = 3;
    EXPECT_TRUE(opportunity.isProfitable());
}

TEST(TriangularOpportunity, SizeIs40Bytes)
{
    // 40 bytes: 1 (direction) + 7 (padding) + 8 + 8 + 8 + 8.
    // Verified by static_assert in header (≤ 48); exact value pinned here.
    EXPECT_EQ(sizeof(TriangularOpportunity), 40u);
}
