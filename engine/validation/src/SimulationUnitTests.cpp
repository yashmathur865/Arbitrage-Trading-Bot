#include <gtest/gtest.h>

#include "simulation/inc/FillSimulator.hpp"
#include "simulation/inc/LatencyModel.hpp"
#include "simulation/inc/SimulatedFill.hpp"
#include "strategy/inc/FeeConstants.hpp"
#include "strategy/inc/StrategyEngine.hpp"

// SimulationUnitTests.cpp — GTest suite for Phase 4 simulation components.
//
// Sub-phases covered so far:
//   4.1 SimulatedFill types
//   4.2 LatencyModel
//   4.3 FillSimulator

using namespace arbitrage::simulation;
using namespace arbitrage::strategy;
using namespace arbitrage::book;

// ---------------------------------------------------------------------------
// Snapshot helpers (reused from strategy tests)
// ---------------------------------------------------------------------------

static CrossRateSnapshot makeSyntheticSnapshot(
    int64_t btcUsdtBid, int64_t btcUsdtAsk,
    int64_t btcUsdtBidQty, int64_t btcUsdtAskQty,
    int64_t ethUsdtBid, int64_t ethUsdtAsk,
    int64_t ethUsdtBidQty, int64_t ethUsdtAskQty,
    int64_t ethBtcBid,  int64_t ethBtcAsk,
    int64_t ethBtcBidQty,  int64_t ethBtcAskQty) noexcept
{
    CrossRateSnapshot snapshot{};
    snapshot.captureTimestampTicks       = 1u;
    snapshot.allSymbolsSynchronized      = true;
    snapshot.btcUsdtBestBidPriceTicks    = btcUsdtBid;
    snapshot.btcUsdtBestAskPriceTicks    = btcUsdtAsk;
    snapshot.btcUsdtBestBidQuantityLots  = btcUsdtBidQty;
    snapshot.btcUsdtBestAskQuantityLots  = btcUsdtAskQty;
    snapshot.ethUsdtBestBidPriceTicks    = ethUsdtBid;
    snapshot.ethUsdtBestAskPriceTicks    = ethUsdtAsk;
    snapshot.ethUsdtBestBidQuantityLots  = ethUsdtBidQty;
    snapshot.ethUsdtBestAskQuantityLots  = ethUsdtAskQty;
    snapshot.ethBtcBestBidPriceTicks     = ethBtcBid;
    snapshot.ethBtcBestAskPriceTicks     = ethBtcAsk;
    snapshot.ethBtcBestBidQuantityLots   = ethBtcBidQty;
    snapshot.ethBtcBestAskQuantityLots   = ethBtcAskQty;
    return snapshot;
}

// Snapshot where Direction A is clearly profitable (ratio ≈ 1.006).
static CrossRateSnapshot makeDirectionAProfitableSnapshot() noexcept
{
    return makeSyntheticSnapshot(
        6'000'000LL, 6'010'000LL, 100'000LL, 100'000LL,
        397'000LL,   398'000LL,   100'000LL, 100'000LL,
        66'600LL,    66'700LL,    100'000LL, 100'000LL);
}

// Snapshot where Direction B is clearly profitable (ratio ≈ 1.011).
static CrossRateSnapshot makeDirectionBProfitableSnapshot() noexcept
{
    return makeSyntheticSnapshot(
        5'990'000LL, 5'980'000LL, 100'000LL, 100'000LL,
        399'000LL,   400'000LL,   100'000LL, 100'000LL,
        65'900LL,    66'000LL,    100'000LL, 100'000LL);
}

// Parity snapshot (zero-spread, no arb opportunity).
static CrossRateSnapshot makeParitySnapshot() noexcept
{
    return makeSyntheticSnapshot(
        6'000'000LL, 6'000'000LL, 100'000LL, 100'000LL,
        396'000LL,   396'000LL,   100'000LL, 100'000LL,
        66'000LL,    66'000LL,    100'000LL, 100'000LL);
}

// ===========================================================================
// Sub-Phase 4.1 — SimulatedFill types
// ===========================================================================

TEST(SimulatedFill, DefaultConstructedStatusIsMissed)
{
    const SimulatedTriangularFill fill{};
    EXPECT_EQ(fill.status, FillStatus::Missed);
}

TEST(SimulatedFill, DefaultConstructedDirectionIsNone)
{
    const SimulatedTriangularFill fill{};
    EXPECT_EQ(fill.direction, TradeDirection::None);
}

TEST(SimulatedFill, DefaultConstructedAllNumericFieldsAreZero)
{
    const SimulatedTriangularFill fill{};
    EXPECT_EQ(fill.notionalUsdtTicks,  0LL);
    EXPECT_EQ(fill.fillRatioPrecision, 0LL);
    EXPECT_EQ(fill.netPnlUsdtTicks,    0LL);
    EXPECT_EQ(fill.netPnlBasisPoints,  0LL);
    EXPECT_EQ(fill.signalFrameIndex,   0u);
    EXPECT_EQ(fill.fillFrameIndex,     0u);
}

TEST(SimulatedFill, SizeIs56Bytes)
{
    // 5 × int64_t + 2 × uint32_t + 2 × uint8_t + 6 trailing pad = 56 bytes.
    // Verified by static_assert in header (≤ 64); exact value pinned here.
    EXPECT_EQ(sizeof(SimulatedTriangularFill), 56u);
}

TEST(SimulatedFill, IsTriviallyCopiable)
{
    static_assert(std::is_trivially_copyable_v<SimulatedTriangularFill>);
    SUCCEED();
}

// ===========================================================================
// Sub-Phase 4.2 — LatencyModel
// ===========================================================================

TEST(LatencyModel, DefaultLatencyIsOneFrame)
{
    const LatencyModel model;
    EXPECT_EQ(model.oneWayLatencyFrames(), LatencyModel::kDefaultOneWayLatencyFrames);
    EXPECT_EQ(model.oneWayLatencyFrames(), 1u);
}

TEST(LatencyModel, FillFrameIndexIsSignalPlusLatency)
{
    const LatencyModel model{ 3u };
    EXPECT_EQ(model.fillFrameIndex(10u), 13u);
    EXPECT_EQ(model.fillFrameIndex(0u),   3u);
    EXPECT_EQ(model.fillFrameIndex(100u), 103u);
}

TEST(LatencyModel, ZeroLatency_SignalAndFillAtSameFrame)
{
    const LatencyModel colocatedModel{ 0u };
    EXPECT_EQ(colocatedModel.oneWayLatencyFrames(), 0u);
    EXPECT_EQ(colocatedModel.fillFrameIndex(42u), 42u);
}

TEST(LatencyModel, CustomLatencyIsPreserved)
{
    const LatencyModel model{ 5u };
    EXPECT_EQ(model.oneWayLatencyFrames(), 5u);
}

// ===========================================================================
// Sub-Phase 4.3 — FillSimulator
// ===========================================================================

TEST(FillSimulator, ZeroQuantityAtFillTime_ReturnsMissed)
{
    // Get a profitable signal from Direction A.
    const StrategyEngine strategyEngine;
    const CrossRateSnapshot signalSnapshot = makeDirectionAProfitableSnapshot();
    const TriangularOpportunity signal = strategyEngine.evaluate(signalSnapshot);
    ASSERT_TRUE(signal.isProfitable());
    ASSERT_EQ(signal.direction, TradeDirection::AToB);

    // Fill snapshot: ETHUSDT ask quantity is zero.
    CrossRateSnapshot fillSnapshot = makeDirectionAProfitableSnapshot();
    fillSnapshot.ethUsdtBestAskQuantityLots = 0;

    const auto fill = FillSimulator::simulate(signal, fillSnapshot, 10u, 11u);

    EXPECT_EQ(fill.status, FillStatus::Missed);
    EXPECT_EQ(fill.direction, TradeDirection::AToB);
    EXPECT_EQ(fill.signalFrameIndex, 10u);
    EXPECT_EQ(fill.fillFrameIndex,   11u);
}

TEST(FillSimulator, ZeroLatency_NetPnlMatchesSignalNetProfitBasisPoints)
{
    // With 0-frame latency, fill-time snapshot == signal-time snapshot.
    // The fill PnL must exactly match the strategy's predicted profit.
    const StrategyEngine strategyEngine;
    const CrossRateSnapshot snapshot = makeDirectionAProfitableSnapshot();
    const TriangularOpportunity signal = strategyEngine.evaluate(snapshot);
    ASSERT_TRUE(signal.isProfitable());

    const auto fill = FillSimulator::simulate(signal, snapshot, 5u, 5u);

    ASSERT_EQ(fill.status, FillStatus::Filled);
    EXPECT_EQ(fill.netPnlBasisPoints, signal.netProfitBasisPoints)
        << "0-latency fill must match strategy's predicted net profit";
    EXPECT_GT(fill.netPnlBasisPoints, 0LL);
    EXPECT_EQ(fill.notionalUsdtTicks, signal.maximumNotionalUsdtTicks);
    // signalRatioPrecision must be stored on the fill for slippage analysis.
    EXPECT_EQ(fill.signalRatioPrecision, signal.grossRatioExcess + kCrossRatePrecision);
    EXPECT_EQ(fill.signalFrameIndex, 5u);
    EXPECT_EQ(fill.fillFrameIndex,   5u);
}

TEST(FillSimulator, PriceMovedToParityAtFillTime_NetPnlIsNegative)
{
    // Direction A signal fires, but by fill time prices returned to parity.
    // Fill ratio ≈ parity (1.0) → gross PnL ≈ 0 → net PnL = 0 - 30 bp fees = -30 bp.
    const StrategyEngine strategyEngine;
    const CrossRateSnapshot signalSnapshot = makeDirectionAProfitableSnapshot();
    const TriangularOpportunity signal = strategyEngine.evaluate(signalSnapshot);
    ASSERT_TRUE(signal.isProfitable());

    const CrossRateSnapshot fillSnapshot = makeParitySnapshot();

    const auto fill = FillSimulator::simulate(signal, fillSnapshot, 10u, 11u);

    ASSERT_EQ(fill.status, FillStatus::Filled);
    // At parity, gross gain = 0, fees = 30 bp → net = -30 bp.
    EXPECT_LT(fill.netPnlBasisPoints, 0LL)
        << "fill at parity prices must produce a loss after fees";
    EXPECT_EQ(fill.netPnlBasisPoints, -kThreeLegFeeBasisPoints)
        << "net PnL at exact parity = -30 bp (fees only)";
}

TEST(FillSimulator, PriceMovedFurtherInOurFavour_HigherPnlThanSignal)
{
    // Prices improved between signal and fill time → PnL exceeds signal prediction.
    const StrategyEngine strategyEngine;
    const CrossRateSnapshot signalSnapshot = makeDirectionAProfitableSnapshot();
    const TriangularOpportunity signal = strategyEngine.evaluate(signalSnapshot);
    ASSERT_TRUE(signal.isProfitable());

    // Fill snapshot with even more favorable Direction A prices.
    // ETHBTC bid raised, BTCUSDT bid raised, ETHUSDT ask lowered.
    CrossRateSnapshot betterFillSnapshot = makeDirectionAProfitableSnapshot();
    betterFillSnapshot.ethBtcBestBidPriceTicks   += 500LL;  // better bid
    betterFillSnapshot.btcUsdtBestBidPriceTicks  += 50'000LL;
    betterFillSnapshot.ethUsdtBestAskPriceTicks  -= 1'000LL;  // lower ask = better for us

    const auto fill = FillSimulator::simulate(signal, betterFillSnapshot, 1u, 2u);

    ASSERT_EQ(fill.status, FillStatus::Filled);
    EXPECT_GT(fill.netPnlBasisPoints, signal.netProfitBasisPoints)
        << "better fill prices must yield higher PnL than the signal predicted";
}

TEST(FillSimulator, DirectionB_ZeroLatency_NetPnlMatchesSignalNetProfit)
{
    // Symmetric test for Direction B.
    const StrategyEngine strategyEngine;
    const CrossRateSnapshot snapshot = makeDirectionBProfitableSnapshot();
    const TriangularOpportunity signal = strategyEngine.evaluate(snapshot);
    ASSERT_TRUE(signal.isProfitable());
    ASSERT_EQ(signal.direction, TradeDirection::BToA);

    const auto fill = FillSimulator::simulate(signal, snapshot, 7u, 7u);

    ASSERT_EQ(fill.status, FillStatus::Filled);
    EXPECT_EQ(fill.netPnlBasisPoints, signal.netProfitBasisPoints);
    EXPECT_GT(fill.netPnlBasisPoints, 0LL);
}

TEST(FillSimulator, FillRatioPrecision_IsPopulatedCorrectly)
{
    // Verify both ratios are stored and differ when prices moved.
    const StrategyEngine strategyEngine;
    const CrossRateSnapshot signalSnapshot = makeDirectionAProfitableSnapshot();
    const TriangularOpportunity signal = strategyEngine.evaluate(signalSnapshot);
    ASSERT_TRUE(signal.isProfitable());

    const CrossRateSnapshot fillSnapshot = makeParitySnapshot();

    const auto fill = FillSimulator::simulate(signal, fillSnapshot, 0u, 1u);
    ASSERT_EQ(fill.status, FillStatus::Filled);

    // signalRatioPrecision = grossRatioExcess + kCrossRatePrecision.
    EXPECT_EQ(fill.signalRatioPrecision, signal.grossRatioExcess + kCrossRatePrecision);

    // Fill ratio at parity ≈ kCrossRatePrecision.
    EXPECT_NEAR(fill.fillRatioPrecision, kCrossRatePrecision, /*tolerance=*/1'000'000LL)
        << "fill ratio at parity snapshot must be near kCrossRatePrecision";

    // Slippage = signalRatio - fillRatio > 0 (prices moved against us).
    EXPECT_GT(fill.signalRatioPrecision, fill.fillRatioPrecision)
        << "signal ratio must exceed fill ratio (prices moved to parity — slippage)";
}

TEST(FillSimulator, UnsynchronizedFillSnapshot_ReturnsMissed)
{
    // If the book is not synchronized at fill time, the order must be Missed.
    const StrategyEngine strategyEngine;
    const CrossRateSnapshot signalSnapshot = makeDirectionAProfitableSnapshot();
    const TriangularOpportunity signal = strategyEngine.evaluate(signalSnapshot);
    ASSERT_TRUE(signal.isProfitable());

    CrossRateSnapshot unsyncFillSnapshot = makeDirectionAProfitableSnapshot();
    unsyncFillSnapshot.allSymbolsSynchronized = false;

    const auto fill = FillSimulator::simulate(signal, unsyncFillSnapshot, 10u, 11u);

    EXPECT_EQ(fill.status, FillStatus::Missed);
    // Signal context preserved on Missed fills for analysis.
    EXPECT_EQ(fill.signalRatioPrecision, signal.grossRatioExcess + kCrossRatePrecision);
}

TEST(FillSimulator, PartialLiquidity_NotionalCappedAtFillTimeDepth)
{
    // Fill-time depth is thinner than signal-time notional.
    // The fill must use the smaller (fill-time) notional.
    const StrategyEngine strategyEngine;
    const CrossRateSnapshot signalSnapshot = makeDirectionAProfitableSnapshot();
    const TriangularOpportunity signal = strategyEngine.evaluate(signalSnapshot);
    ASSERT_TRUE(signal.isProfitable());
    ASSERT_GT(signal.maximumNotionalUsdtTicks, 0LL);

    // Thin ETHUSDT ask: 20 lots = 0.002 ETH at $400 = $0.80 = 80 ticks.
    // This is well below the signal notional ($100 cap = 10,000 ticks).
    CrossRateSnapshot thinFillSnapshot = makeDirectionAProfitableSnapshot();
    thinFillSnapshot.ethUsdtBestAskQuantityLots = 20LL;

    const auto fill = FillSimulator::simulate(signal, thinFillSnapshot, 3u, 4u);

    ASSERT_EQ(fill.status, FillStatus::Filled);
    EXPECT_LT(fill.notionalUsdtTicks, signal.maximumNotionalUsdtTicks)
        << "thin fill book must cap the deployed notional";
    EXPECT_GT(fill.notionalUsdtTicks, 0LL)
        << "some notional must be filled (capacity > 0)";
}

