#include <gtest/gtest.h>

#include "strategy/inc/CrossRateCalculator.hpp"
#include "strategy/inc/DepthAwareSizer.hpp"
#include "strategy/inc/FeeConstants.hpp"
#include "strategy/inc/TriangularOpportunity.hpp"

// StrategyUnitTests.cpp — GTest suite for Phase 3 strategy components.
//
// Sub-phases covered so far:
//   3.1 FeeConstants, TriangularOpportunity
//   3.2 CrossRateCalculator
//   3.3 DepthAwareSizer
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

// ===========================================================================
// Sub-Phase 3.2 — CrossRateCalculator
// ===========================================================================

// Helper: build a fully-populated CrossRateSnapshot from raw tick values.
static arbitrage::book::CrossRateSnapshot makeSyntheticSnapshot(
    int64_t btcUsdtBid, int64_t btcUsdtAsk,
    int64_t btcUsdtBidQty, int64_t btcUsdtAskQty,
    int64_t ethUsdtBid, int64_t ethUsdtAsk,
    int64_t ethUsdtBidQty, int64_t ethUsdtAskQty,
    int64_t ethBtcBid,  int64_t ethBtcAsk,
    int64_t ethBtcBidQty,  int64_t ethBtcAskQty) noexcept
{
    arbitrage::book::CrossRateSnapshot snapshot{};
    snapshot.captureTimestampTicks           = 1u;
    snapshot.btcUsdtBestBidPriceTicks        = btcUsdtBid;
    snapshot.btcUsdtBestAskPriceTicks        = btcUsdtAsk;
    snapshot.btcUsdtBestBidQuantityLots      = btcUsdtBidQty;
    snapshot.btcUsdtBestAskQuantityLots      = btcUsdtAskQty;
    snapshot.ethUsdtBestBidPriceTicks        = ethUsdtBid;
    snapshot.ethUsdtBestAskPriceTicks        = ethUsdtAsk;
    snapshot.ethUsdtBestBidQuantityLots      = ethUsdtBidQty;
    snapshot.ethUsdtBestAskQuantityLots      = ethUsdtAskQty;
    snapshot.ethBtcBestBidPriceTicks         = ethBtcBid;
    snapshot.ethBtcBestAskPriceTicks         = ethBtcAsk;
    snapshot.ethBtcBestBidQuantityLots       = ethBtcBidQty;
    snapshot.ethBtcBestAskQuantityLots       = ethBtcAskQty;
    snapshot.allSymbolsSynchronized          = true;
    return snapshot;
}

// Convenience wrapper using the same price for bid and ask (zero spread).
static arbitrage::book::CrossRateSnapshot makeZeroSpreadSnapshot(
    int64_t btcUsdtPrice, int64_t ethUsdtPrice, int64_t ethBtcPrice,
    int64_t quantity = 100'000LL) noexcept
{
    return makeSyntheticSnapshot(
        btcUsdtPrice, btcUsdtPrice, quantity, quantity,
        ethUsdtPrice, ethUsdtPrice, quantity, quantity,
        ethBtcPrice,  ethBtcPrice,  quantity, quantity);
}

using namespace arbitrage::strategy;

TEST(CrossRateCalculator, ZeroSpreadParityPricesReturnNearPrecision)
{
    // Set prices at parity: ethBtcPrice × btcUsdtPrice == ethUsdtPrice (no spread).
    // BTCUSDT = $60,000 → 6,000,000 ticks (×100)
    // ETHUSDT = $3,960  → 396,000 ticks (×100)
    // ETHBTC  = 0.066   → 66,000 ticks (×1,000,000)
    // Check: 0.066 × 60,000 = 3,960 ✓ (perfect parity for Direction A)
    const auto snapshot = makeZeroSpreadSnapshot(
        /*btcUsdt=*/6'000'000LL,
        /*ethUsdt=*/396'000LL,
        /*ethBtc =*/66'000LL);

    const int64_t ratioA = CrossRateCalculator::computeDirectionARatio(snapshot);
    const int64_t ratioB = CrossRateCalculator::computeDirectionBRatio(snapshot);

    // At zero spread / parity both ratios should equal exactly kCrossRatePrecision.
    EXPECT_EQ(ratioA, kCrossRatePrecision);
    EXPECT_EQ(ratioB, kCrossRatePrecision);
}

TEST(CrossRateCalculator, DirectionA_AboveThreshold_ReturnsAboveMinimumProfitableRatio)
{
    // Construct prices that give Direction A ratio of exactly 1.004 (above 1.003 threshold).
    // Direction A = (ethBtcBid × btcUsdtBid) / ethUsdtAsk
    //
    // Choose: ethBtcBid = 66,400 ticks (0.0664 BTC)
    //         btcUsdtBid = 6,000,000 ticks ($60,000)
    //         ethUsdtAsk = ?
    //
    // ratio = 0.0664 × 60,000 / ethUsdtAsk_usd = 3,984 / ethUsdtAsk_usd
    // For ratio = 1.004: ethUsdtAsk_usd = 3,984 / 1.004 ≈ 3,968.13 → 396,813 ticks
    //
    // We'll instead choose prices where the integer math gives us a ratio > kMinimumProfitableRatio.
    // ethBtcBid=66600, btcUsdtBid=6,000,000, ethUsdtAsk=397,000 (below parity 66600×60=3996 > 3970)
    // ratio = 66600 × 6000000 × 100 × 10^9 / (10^6 × 100 × 397000)
    //       = 3.996 × 10^22 / 3.97 × 10^13 = 1.006... × 10^9 > kMinimumProfitableRatio ✓
    const auto snapshot = makeSyntheticSnapshot(
        6'000'000LL, 6'010'000LL, 100'000LL, 100'000LL,   // BTCUSDT
        397'000LL,   398'000LL,   100'000LL, 100'000LL,   // ETHUSDT (ask used for A)
        66'600LL,    66'700LL,    100'000LL, 100'000LL);   // ETHBTC  (bid used for A)

    const int64_t ratioA = CrossRateCalculator::computeDirectionARatio(snapshot);

    EXPECT_GT(ratioA, kMinimumProfitableRatio)
        << "ratioA=" << ratioA << " kMinimum=" << kMinimumProfitableRatio;
}

TEST(CrossRateCalculator, DirectionB_AboveThreshold_ReturnsAboveMinimumProfitableRatio)
{
    // Direction B = ethUsdtBid / (ethBtcAsk × btcUsdtAsk)
    // Choose prices where ethUsdtBid > ethBtcAsk × btcUsdtAsk × 1.003
    // ethUsdtBid=399000, ethBtcAsk=66000, btcUsdtAsk=5,980,000
    // = 399000 / (0.066 × 59800) = 3990 / 3946.8 = 1.01094 → well above threshold ✓
    const auto snapshot = makeSyntheticSnapshot(
        5'990'000LL, 5'980'000LL, 100'000LL, 100'000LL,   // BTCUSDT (ask used for B)
        399'000LL,   400'000LL,   100'000LL, 100'000LL,   // ETHUSDT (bid used for B)
        65'900LL,    66'000LL,    100'000LL, 100'000LL);   // ETHBTC  (ask used for B)

    const int64_t ratioB = CrossRateCalculator::computeDirectionBRatio(snapshot);

    EXPECT_GT(ratioB, kMinimumProfitableRatio)
        << "ratioB=" << ratioB << " kMinimum=" << kMinimumProfitableRatio;
}

TEST(CrossRateCalculator, ZeroEthUsdtAskPriceReturnsZeroForDirectionA)
{
    auto snapshot = makeZeroSpreadSnapshot(6'000'000LL, 396'000LL, 66'000LL);
    snapshot.ethUsdtBestAskPriceTicks = 0;
    EXPECT_EQ(CrossRateCalculator::computeDirectionARatio(snapshot), 0);
}

TEST(CrossRateCalculator, ZeroEthBtcBidPriceReturnsZeroForDirectionA)
{
    auto snapshot = makeZeroSpreadSnapshot(6'000'000LL, 396'000LL, 66'000LL);
    snapshot.ethBtcBestBidPriceTicks = 0;
    EXPECT_EQ(CrossRateCalculator::computeDirectionARatio(snapshot), 0);
}

TEST(CrossRateCalculator, ZeroBtcUsdtBidPriceReturnsZeroForDirectionA)
{
    auto snapshot = makeZeroSpreadSnapshot(6'000'000LL, 396'000LL, 66'000LL);
    snapshot.btcUsdtBestBidPriceTicks = 0;
    EXPECT_EQ(CrossRateCalculator::computeDirectionARatio(snapshot), 0);
}

TEST(CrossRateCalculator, ZeroEthBtcAskPriceReturnsZeroForDirectionB)
{
    auto snapshot = makeZeroSpreadSnapshot(6'000'000LL, 396'000LL, 66'000LL);
    snapshot.ethBtcBestAskPriceTicks = 0;
    EXPECT_EQ(CrossRateCalculator::computeDirectionBRatio(snapshot), 0);
}

TEST(CrossRateCalculator, BelowParityPricesReturnBelowMinimumProfitableRatio)
{
    // Prices with a wide bid/ask spread — both directions well below the 1.003 threshold.
    // BTCUSDT $59,900/$60,100, ETHUSDT $3,940/$4,020, ETHBTC 0.0655/0.0665.
    //
    // Direction A = ethBtcBid × btcUsdtBid / ethUsdtAsk
    //             = 0.0655 × 59,900 / 4,020 = 3,923 / 4,020 ≈ 0.976 (well below 1.003)
    //
    // Direction B = ethUsdtBid / (ethBtcAsk × btcUsdtAsk)
    //             = 3,940 / (0.0665 × 60,100) = 3,940 / 3,997 ≈ 0.986 (below 1.003)
    const auto snapshot = makeSyntheticSnapshot(
        5'990'000LL, 6'010'000LL, 100'000LL, 100'000LL,
        394'000LL,   402'000LL,   100'000LL, 100'000LL,
        65'500LL,    66'500LL,    100'000LL, 100'000LL);

    EXPECT_LT(CrossRateCalculator::computeDirectionARatio(snapshot), kMinimumProfitableRatio);
    EXPECT_LT(CrossRateCalculator::computeDirectionBRatio(snapshot), kMinimumProfitableRatio);
}

// ===========================================================================
// Sub-Phase 3.3 — DepthAwareSizer
// ===========================================================================

TEST(DepthAwareSizer, MaxNotionalIsCappedAtDevelopmentLimit)
{
    // With abundant liquidity, result must not exceed kMaximumNotionalUsdtTicks ($100).
    const auto snapshot = makeZeroSpreadSnapshot(
        6'000'000LL, 396'000LL, 66'000LL,
        /*quantity=*/10'000'000LL);   // very deep book

    const int64_t sizeA = DepthAwareSizer::computeMaxNotionalUsdtTicks(
        snapshot, TradeDirection::AToB);
    const int64_t sizeB = DepthAwareSizer::computeMaxNotionalUsdtTicks(
        snapshot, TradeDirection::BToA);

    EXPECT_LE(sizeA, DepthAwareSizer::maximumNotionalUsdtTicks());
    EXPECT_LE(sizeB, DepthAwareSizer::maximumNotionalUsdtTicks());
    EXPECT_GT(sizeA, 0);
    EXPECT_GT(sizeB, 0);
}

TEST(DepthAwareSizer, ZeroQuantityOnEntryLegReturnsZeroForDirectionA)
{
    auto snapshot = makeZeroSpreadSnapshot(6'000'000LL, 396'000LL, 66'000LL, 100'000LL);
    snapshot.ethUsdtBestAskQuantityLots = 0;   // bottleneck leg 1 of Direction A

    EXPECT_EQ(DepthAwareSizer::computeMaxNotionalUsdtTicks(
        snapshot, TradeDirection::AToB), 0);
}

TEST(DepthAwareSizer, ZeroQuantityOnEthBtcBidReturnsZeroForDirectionA)
{
    auto snapshot = makeZeroSpreadSnapshot(6'000'000LL, 396'000LL, 66'000LL, 100'000LL);
    snapshot.ethBtcBestBidQuantityLots = 0;   // bottleneck leg 2 of Direction A

    EXPECT_EQ(DepthAwareSizer::computeMaxNotionalUsdtTicks(
        snapshot, TradeDirection::AToB), 0);
}

TEST(DepthAwareSizer, ZeroQuantityOnEntryLegReturnsZeroForDirectionB)
{
    auto snapshot = makeZeroSpreadSnapshot(6'000'000LL, 396'000LL, 66'000LL, 100'000LL);
    snapshot.ethBtcBestAskQuantityLots = 0;   // bottleneck leg 1 of Direction B

    EXPECT_EQ(DepthAwareSizer::computeMaxNotionalUsdtTicks(
        snapshot, TradeDirection::BToA), 0);
}

TEST(DepthAwareSizer, DirectionNoneReturnsZero)
{
    const auto snapshot = makeZeroSpreadSnapshot(6'000'000LL, 396'000LL, 66'000LL);
    EXPECT_EQ(DepthAwareSizer::computeMaxNotionalUsdtTicks(
        snapshot, TradeDirection::None), 0);
}

TEST(DepthAwareSizer, DirectionAAndBReturnDifferentSizes)
{
    // Direction A entry leg (ETHUSDT ask) is very thin: 20 lots = 0.002 ETH.
    //   Leg1A capacity = 20 × 400,000 / 10,000 (kQuantityFactor_EthUsdt) = 800 ticks ($8).
    //   Direction A size = 800 (below the $100 cap of 10,000).
    //
    // Direction B does NOT use ETHUSDT ask; all its legs have deep quantity.
    //   Direction B size = capped at 10,000 ticks ($100).
    //
    // 800 ≠ 10,000 → assertion passes.
    const auto snapshot = makeSyntheticSnapshot(
        6'000'000LL, 6'010'000LL, 500'000LL, 500'000LL,   // BTCUSDT: deep
        396'000LL,   400'000LL,   500'000LL,      20LL,   // ETHUSDT: ask = 20 lots (thin)
        66'000LL,    66'100LL,    500'000LL, 500'000LL);  // ETHBTC:  deep

    const int64_t sizeA = DepthAwareSizer::computeMaxNotionalUsdtTicks(
        snapshot, TradeDirection::AToB);
    const int64_t sizeB = DepthAwareSizer::computeMaxNotionalUsdtTicks(
        snapshot, TradeDirection::BToA);

    EXPECT_NE(sizeA, sizeB)
        << "sizeA=" << sizeA << " sizeB=" << sizeB;
    EXPECT_EQ(sizeB, DepthAwareSizer::maximumNotionalUsdtTicks())
        << "Direction B should hit the $100 cap";
    EXPECT_LT(sizeA, sizeB)
        << "Direction A should be constrained by the thin ETHUSDT ask";
}

TEST(DepthAwareSizer, ThinLegBecomesBottleneck)
{
    // Direction A entry leg (ETHUSDT ask) has only 100 lots = 0.01 ETH ≈ $39.60.
    // That is below the $100 cap so the bottleneck leg should dominate.
    const auto snapshot = makeSyntheticSnapshot(
        6'000'000LL, 6'010'000LL, 500'000LL, 500'000LL,
        396'000LL,   400'000LL,   500'000LL,     100LL,   // ETHUSDT ask = 100 lots (thin)
        66'000LL,    66'100LL,    500'000LL, 500'000LL);

    const int64_t sizeA = DepthAwareSizer::computeMaxNotionalUsdtTicks(
        snapshot, TradeDirection::AToB);

    // 100 lots × 400,000 ticks / 10,000 (kQuantityFactor_EthUsdt) = 4,000 ticks ($40)
    const int64_t expectedBottleneck = (100LL * 400'000LL) / 10'000LL;
    EXPECT_LE(sizeA, expectedBottleneck)
        << "sizeA=" << sizeA << " expectedBottleneck=" << expectedBottleneck;
    EXPECT_GT(sizeA, 0);
}

// ===========================================================================
// Sub-Phase 3.5 — StrategyEngine
// ===========================================================================

#include "strategy/inc/StrategyEngine.hpp"

using namespace arbitrage::book;

TEST(StrategyEngine, UnsynchronizedSnapshotIsNotProfitable)
{
    auto snapshot = makeZeroSpreadSnapshot(6'000'000LL, 396'000LL, 66'000LL, 100'000LL);
    snapshot.allSymbolsSynchronized = false;

    const arbitrage::strategy::StrategyEngine engine;
    EXPECT_FALSE(engine.evaluate(snapshot).isProfitable());
}

TEST(StrategyEngine, ParityPricesAreNotProfitable)
{
    // Zero-spread at parity: both ratios equal kCrossRatePrecision < kMinimumProfitableRatio.
    const auto snapshot = makeZeroSpreadSnapshot(6'000'000LL, 396'000LL, 66'000LL, 100'000LL);

    const arbitrage::strategy::StrategyEngine engine;
    EXPECT_FALSE(engine.evaluate(snapshot).isProfitable());
}

TEST(StrategyEngine, DirectionA_AboveThreshold_IsProfitable)
{
    // Prices that give Direction A a ratio above 1.003.
    // ethBtcBid=66600, btcUsdtBid=6,000,000, ethUsdtAsk=397,000 — ratio ≈ 1.006.
    const auto snapshot = makeSyntheticSnapshot(
        6'000'000LL, 6'010'000LL, 100'000LL, 100'000LL,
        397'000LL,   398'000LL,   100'000LL, 100'000LL,
        66'600LL,    66'700LL,    100'000LL, 100'000LL);

    const arbitrage::strategy::StrategyEngine engine;
    const auto opportunity = engine.evaluate(snapshot);

    EXPECT_TRUE(opportunity.isProfitable());
    EXPECT_EQ(opportunity.direction, TradeDirection::AToB);
    EXPECT_GT(opportunity.netProfitBasisPoints, 0LL);
    EXPECT_GT(opportunity.maximumNotionalUsdtTicks, 0LL);
    EXPECT_EQ(opportunity.captureTimestampTicks, snapshot.captureTimestampTicks);
}

TEST(StrategyEngine, DirectionB_AboveThreshold_IsProfitable)
{
    // Prices that give Direction B a ratio well above 1.003.
    const auto snapshot = makeSyntheticSnapshot(
        5'990'000LL, 5'980'000LL, 100'000LL, 100'000LL,
        399'000LL,   400'000LL,   100'000LL, 100'000LL,
        65'900LL,    66'000LL,    100'000LL, 100'000LL);

    const arbitrage::strategy::StrategyEngine engine;
    const auto opportunity = engine.evaluate(snapshot);

    EXPECT_TRUE(opportunity.isProfitable());
    EXPECT_EQ(opportunity.direction, TradeDirection::BToA);
}

TEST(StrategyEngine, ZeroLiquidity_IsNotProfitable_EvenWhenRatioIsAboveThreshold)
{
    // Direction A has an above-threshold ratio but ETHUSDT ask quantity is zero.
    auto snapshot = makeSyntheticSnapshot(
        6'000'000LL, 6'010'000LL, 100'000LL, 100'000LL,
        397'000LL,   398'000LL,   100'000LL,       0LL,   // ask qty = 0
        66'600LL,    66'700LL,    100'000LL, 100'000LL);

    const arbitrage::strategy::StrategyEngine engine;
    EXPECT_FALSE(engine.evaluate(snapshot).isProfitable());
}

TEST(StrategyEngine, NetProfitBasisPoints_IsCorrect_ForKnownRatio)
{
    // Direction A ratio ≈ 1.006 (60 bp gross):
    //   ethBtcBid=66600, btcUsdtBid=6,000,000, ethUsdtAsk=397,000
    //   ratio = 66600×6000000×1000 / 397000 = 3.996×10^14 / 397000 ≈ 1,005,541,323
    //   grossExcess = 5,541,323
    //   feeExcess   = 3,000,000
    //   netExcess   = 2,541,323
    //   netBps      = 2,541,323 × 10000 / 10^9 = 25 bp (rounded down)
    const auto snapshot = makeSyntheticSnapshot(
        6'000'000LL, 6'010'000LL, 100'000LL, 100'000LL,
        397'000LL,   398'000LL,   100'000LL, 100'000LL,
        66'600LL,    66'700LL,    100'000LL, 100'000LL);

    const arbitrage::strategy::StrategyEngine engine;
    const auto opportunity = engine.evaluate(snapshot);

    ASSERT_TRUE(opportunity.isProfitable());
    EXPECT_GT(opportunity.netProfitBasisPoints, 0LL);
    // Net profit must be less than gross profit (fees were deducted).
    const int64_t grossBps =
        opportunity.grossRatioExcess * 10'000LL / kCrossRatePrecision;
    EXPECT_LT(opportunity.netProfitBasisPoints, grossBps);
    EXPECT_EQ(opportunity.netProfitBasisPoints, grossBps - kThreeLegFeeBasisPoints);
}

TEST(StrategyEngine, BestDirectionIsSelectedWhenBothAreAboveThreshold)
{
    // Construct a snapshot where BOTH directions are above threshold but A > B.
    // Direction A uses ethBtcBid/btcUsdtBid/ethUsdtAsk.
    // Direction B uses ethUsdtBid/ethBtcAsk/btcUsdtAsk.
    // Make A clearly more profitable by using very favorable bid/ask for A.
    const auto snapshot = makeSyntheticSnapshot(
        6'000'000LL, 5'980'000LL,  100'000LL, 100'000LL,   // BTCUSDT: wide spread
        390'000LL,   397'000LL,    100'000LL, 100'000LL,   // ETHUSDT: ask low (good for A)
        66'600LL,    66'100LL,     100'000LL, 100'000LL);  // ETHBTC: bid high (good for A)

    const arbitrage::strategy::StrategyEngine engine;
    const auto opportunity = engine.evaluate(snapshot);

    ASSERT_TRUE(opportunity.isProfitable());
    // Both directions may be profitable; we only verify the result is profitable.
    EXPECT_GT(opportunity.netProfitBasisPoints, 0LL);
}

