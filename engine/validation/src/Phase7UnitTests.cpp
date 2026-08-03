#include <gtest/gtest.h>

// Phase7UnitTests.cpp — offline unit tests for Phase 7 components.
// All tests are network-free.  For live WS tests see WebSocketIntegrationTests.cpp.

#include "broker/inc/BinanceAuthenticator.hpp"
#include "broker/inc/BalanceChecker.hpp"
#include "broker/inc/ExecutionMetrics.hpp"
#include "broker/inc/ListenKeyManager.hpp"
#include "broker/inc/UserDataStreamClient.hpp"
#include "broker/inc/WebSocketOrderClient.hpp"

using namespace arbitrage::broker;

// ===========================================================================
// ListenKeyManager
// ===========================================================================

TEST(ListenKeyManager, DefaultState_ListenKeyIsEmpty)
{
    const BinanceAuthenticator auth{ "/tmp/nonexistent_p7_test.json" };
    ListenKeyManager manager{ auth, true };
    EXPECT_TRUE(manager.listenKey().empty());
}

TEST(ListenKeyManager, UnloadedAuth_ObtainReturnsFalse)
{
    const BinanceAuthenticator auth{ "/tmp/nonexistent_p7_test.json" };
    ASSERT_FALSE(auth.isLoaded());
    ListenKeyManager manager{ auth, true };
    EXPECT_FALSE(manager.obtain());
}

TEST(ListenKeyManager, StopWithoutStart_DoesNotCrash)
{
    const BinanceAuthenticator auth{ "/tmp/nonexistent_p7_test.json" };
    ListenKeyManager manager{ auth, true };
    manager.stop();  // never started — must not crash or hang
    SUCCEED();
}

// ===========================================================================
// UserDataStreamClient
// ===========================================================================

TEST(UserDataStreamClient, DefaultState_NotConnected)
{
    const BinanceAuthenticator auth{ "/tmp/nonexistent_p7_test.json" };
    ListenKeyManager manager{ auth, true };
    UserDataStreamClient uds{ manager, true };
    EXPECT_FALSE(uds.isConnected());
    EXPECT_EQ(uds.totalFillsReceived(), 0u);
}

TEST(UserDataStreamClient, StopWithoutStart_DoesNotCrash)
{
    const BinanceAuthenticator auth{ "/tmp/nonexistent_p7_test.json" };
    ListenKeyManager manager{ auth, true };
    UserDataStreamClient uds{ manager, true };
    uds.stop();  // never started — must not crash
    SUCCEED();
}

// ===========================================================================
// WebSocketOrderClient
// ===========================================================================

TEST(WebSocketOrderClient, DefaultState_NotConnected)
{
    const BinanceAuthenticator auth{ "/tmp/nonexistent_p7_test.json" };
    WebSocketOrderClient client{ auth, true };
    EXPECT_FALSE(client.isConnected());
}

TEST(WebSocketOrderClient, UnloadedAuth_ConnectReturnsFalse)
{
    const BinanceAuthenticator auth{ "/tmp/nonexistent_p7_test.json" };
    ASSERT_FALSE(auth.isLoaded());
    WebSocketOrderClient client{ auth, true };
    EXPECT_FALSE(client.connect());
}

TEST(WebSocketOrderClient, Disconnect_WhenNotConnected_DoesNotCrash)
{
    const BinanceAuthenticator auth{ "/tmp/nonexistent_p7_test.json" };
    WebSocketOrderClient client{ auth, true };
    client.disconnect();  // never connected
    SUCCEED();
}

TEST(WebSocketOrderClient, SubmitMarketOrder_WhenNotConnected_ReturnsLocalError)
{
    const BinanceAuthenticator auth{ "/tmp/nonexistent_p7_test.json" };
    WebSocketOrderClient client{ auth, true };
    ASSERT_FALSE(client.isConnected());

    OrderRequest request{};
    request.symbolId     = arbitrage::exchange::SymbolId::BtcUsdt;
    request.side         = OrderSide::Buy;
    request.quantityLots = 100LL;

    const OrderResult result = client.submitMarketOrder(request);
    EXPECT_EQ(result.status, OrderStatus::LocalError);
}

// ===========================================================================
// BalanceChecker
// ===========================================================================

TEST(BalanceChecker, DefaultBalance_NotLoaded)
{
    const BinanceAuthenticator auth{ "/tmp/nonexistent_p7_test.json" };
    BalanceChecker checker{ auth, true };
    EXPECT_FALSE(checker.balance().loaded);
    EXPECT_EQ(checker.balance().usdtFreeQuantityTicks, 0LL);
    EXPECT_EQ(checker.balance().ethFreeQuantityLots, 0LL);
    EXPECT_EQ(checker.balance().btcFreeQuantityLots, 0LL);
}

TEST(BalanceChecker, UnloadedAuth_RefreshReturnsFalse)
{
    const BinanceAuthenticator auth{ "/tmp/nonexistent_p7_test.json" };
    ASSERT_FALSE(auth.isLoaded());
    BalanceChecker checker{ auth, true };
    EXPECT_FALSE(checker.refresh());
}

TEST(BalanceChecker, CanAttemptTrade_UnloadedBalance_ReturnsTrue)
{
    // With no balance loaded, should conservatively allow trading.
    const BinanceAuthenticator auth{ "/tmp/nonexistent_p7_test.json" };
    BalanceChecker checker{ auth, true };
    ASSERT_FALSE(checker.balance().loaded);

    arbitrage::strategy::TriangularOpportunity opp;
    opp.direction                = arbitrage::strategy::TradeDirection::AToB;
    opp.maximumNotionalUsdtTicks = 10'000LL;

    arbitrage::book::CrossRateSnapshot snap;
    snap.btcUsdtBestAskPriceTicks = 6'000'000LL;
    snap.allSymbolsSynchronized   = true;

    EXPECT_TRUE(checker.canAttemptTrade(opp, snap));
}

// ===========================================================================
// ExecutionMetrics
// ===========================================================================

TEST(ExecutionMetrics, DefaultState_AllZero)
{
    ExecutionMetrics metrics;
    EXPECT_EQ(metrics.totalAttempts(), 0u);
    EXPECT_EQ(metrics.totalCompleted(), 0u);
    EXPECT_EQ(metrics.totalUnwound(), 0u);
    const auto summary = metrics.snapshotSummary();
    EXPECT_EQ(summary.totalAttempts, 0u);
    EXPECT_DOUBLE_EQ(summary.avgSignalToFillUs, 0.0);
    EXPECT_EQ(summary.avgSlippageBps, 0LL);
}

TEST(ExecutionMetrics, RecordAttempt_CompletedIncrementsCounters)
{
    ExecutionMetrics metrics;
    // Simulate: signal at t=100 ticks, fill at t=200 ticks.
    // With calibrated TSC, this is ~100 * nanosPerTick nanoseconds.
    // Use 0 for timestamps to avoid divide by zero in conversion.
    metrics.recordAttempt(0u, 0u, 20LL, 15LL, true);
    EXPECT_EQ(metrics.totalAttempts(), 1u);
    EXPECT_EQ(metrics.totalCompleted(), 1u);
    EXPECT_EQ(metrics.totalUnwound(), 0u);
}

TEST(ExecutionMetrics, RecordAttempt_UnwindIncrementsUnwoundCounter)
{
    ExecutionMetrics metrics;
    metrics.recordAttempt(0u, 0u, 20LL, -5LL, false);
    EXPECT_EQ(metrics.totalAttempts(), 1u);
    EXPECT_EQ(metrics.totalCompleted(), 0u);
    EXPECT_EQ(metrics.totalUnwound(), 1u);
}

TEST(ExecutionMetrics, SnapshotSummary_ReflectsMultipleAttempts)
{
    ExecutionMetrics metrics;
    metrics.recordAttempt(0u, 0u, 20LL, 18LL, true);
    metrics.recordAttempt(0u, 0u, 20LL, 15LL, true);
    metrics.recordAttempt(0u, 0u, 20LL, -5LL, false);

    const auto summary = metrics.snapshotSummary();
    EXPECT_EQ(summary.totalAttempts, 3u);
    EXPECT_EQ(summary.totalCompleted, 2u);
    EXPECT_EQ(summary.totalUnwound, 1u);
}
