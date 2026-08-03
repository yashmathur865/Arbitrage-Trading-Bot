#include <gtest/gtest.h>

// WebSocketIntegrationTests.cpp — Phase 7.7: live WS API tests against Binance testnet.
//
// ALL tests skip via GTEST_SKIP() when /tmp/binance_testnet_config.json is absent.
// Run separately: cd build && ./websocket_integration_tests

#include "broker/inc/BinanceAuthenticator.hpp"
#include "broker/inc/BalanceChecker.hpp"
#include "broker/inc/ListenKeyManager.hpp"
#include "broker/inc/UserDataStreamClient.hpp"
#include "broker/inc/WebSocketOrderClient.hpp"
#include "exchange/inc/BinanceTypes.hpp"

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

using namespace arbitrage::broker;
using namespace arbitrage::exchange;

// ---------------------------------------------------------------------------
static constexpr const char* kTestnetCredentials = "/tmp/binance_testnet_config.json";

[[nodiscard]] static bool credentialsAvailable() noexcept
{
    const BinanceAuthenticator auth{ kTestnetCredentials };
    return auth.isLoaded() && auth.isTestnet();
}

struct WsTestFixture : public ::testing::Test
{
    static BinanceAuthenticator* auth;
    static void SetUpTestSuite()
    {
        if (credentialsAvailable())
            auth = new BinanceAuthenticator{ kTestnetCredentials };
    }
    static void TearDownTestSuite()
    {
        delete auth;
        auth = nullptr;
    }
};
BinanceAuthenticator* WsTestFixture::auth = nullptr;

// ---------------------------------------------------------------------------
// 7.7.1 — ListenKeyManager
// ---------------------------------------------------------------------------

TEST_F(WsTestFixture, ListenKeyManager_Obtain_Returns64CharKey)
{
    if (!credentialsAvailable())
        GTEST_SKIP() << "No credentials at " << kTestnetCredentials;

    ListenKeyManager manager{ *auth, true };
    ASSERT_TRUE(manager.obtain());
    EXPECT_EQ(manager.listenKey().size(), 64u)
        << "Binance listen keys are always 64 hex characters";
}

// ---------------------------------------------------------------------------
// 7.7.2 — UserDataStreamClient
// ---------------------------------------------------------------------------

TEST_F(WsTestFixture, UserDataStreamClient_Connects_IsConnectedBecomesTrue)
{
    if (!credentialsAvailable())
        GTEST_SKIP() << "No credentials at " << kTestnetCredentials;

    ListenKeyManager manager{ *auth, true };
    ASSERT_TRUE(manager.obtain());

    UserDataStreamClient uds{ manager, true };
    uds.start();

    // Give it 3 seconds to connect.
    std::this_thread::sleep_for(std::chrono::seconds{ 3 });
    EXPECT_TRUE(uds.isConnected()) << "UDS must be connected after 3s";
    uds.stop();
}

// ---------------------------------------------------------------------------
// 7.7.3 — WebSocketOrderClient
// ---------------------------------------------------------------------------

TEST_F(WsTestFixture, WsOrderClient_Connect_IsConnectedReturnsTrue)
{
    if (!credentialsAvailable())
        GTEST_SKIP() << "No credentials at " << kTestnetCredentials;

    WebSocketOrderClient client{ *auth, true };
    EXPECT_TRUE(client.connect());
    EXPECT_TRUE(client.isConnected());
    client.disconnect();
}

TEST_F(WsTestFixture, WsOrderClient_CancelAllOrders_SucceedsWhenEmpty)
{
    if (!credentialsAvailable())
        GTEST_SKIP() << "No credentials at " << kTestnetCredentials;

    WebSocketOrderClient client{ *auth, true };
    ASSERT_TRUE(client.connect());

    // With no open orders, cancelAllOrders should return 0 without crashing.
    const uint32_t count = client.cancelAllOrders(SymbolId::BtcUsdt);
    EXPECT_EQ(count, 0u);
    client.disconnect();
}

TEST_F(WsTestFixture, WsOrderClient_SubmitMarketOrder_ReturnsNotLocalError)
{
    if (!credentialsAvailable())
        GTEST_SKIP() << "No credentials at " << kTestnetCredentials;

    WebSocketOrderClient client{ *auth, true, 10'000 };
    ASSERT_TRUE(client.connect());

    OrderRequest request{};
    request.symbolId      = SymbolId::BtcUsdt;
    request.side          = OrderSide::Buy;
    request.quantityLots  = 1LL;   // 0.00001 BTC — testnet minimum
    request.clientOrderId = 9'999'999u;

    const OrderResult result = client.submitMarketOrder(request);

    EXPECT_NE(result.status, OrderStatus::LocalError)
        << "WS order must reach the exchange (not LocalError)";

    std::printf("[ws-integration] BTCUSDT BUY 0.00001 via WS → status=%d orderId=%llu\n",
                static_cast<int>(result.status),
                static_cast<unsigned long long>(result.exchangeOrderId));
    client.disconnect();
}

TEST_F(WsTestFixture, WsOrderClient_SubmitLatency_Under500Ms)
{
    if (!credentialsAvailable())
        GTEST_SKIP() << "No credentials at " << kTestnetCredentials;

    WebSocketOrderClient client{ *auth, true, 10'000 };
    ASSERT_TRUE(client.connect());

    // First order (connection already open — no handshake overhead).
    OrderRequest request{};
    request.symbolId      = SymbolId::BtcUsdt;
    request.side          = OrderSide::Buy;
    request.quantityLots  = 1LL;
    request.clientOrderId = 9'999'998u;

    const auto before = std::chrono::steady_clock::now();
    client.submitMarketOrder(request);
    const auto after  = std::chrono::steady_clock::now();

    const auto latencyMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(after - before).count();

    std::printf("[ws-integration] WS order latency: %lld ms\n",
                static_cast<long long>(latencyMs));

    // WS orders on an already-open connection should be faster than REST.
    // 500 ms is a conservative upper bound even on slow internet.
    EXPECT_LT(latencyMs, 500LL) << "WS order latency must be < 500 ms";
    client.disconnect();
}

// ---------------------------------------------------------------------------
// 7.7.4 — BalanceChecker
// ---------------------------------------------------------------------------

TEST_F(WsTestFixture, BalanceChecker_Refresh_LoadsNonZeroUsdt)
{
    if (!credentialsAvailable())
        GTEST_SKIP() << "No credentials at " << kTestnetCredentials;

    BalanceChecker checker{ *auth, true };
    ASSERT_TRUE(checker.refresh());
    EXPECT_TRUE(checker.balance().loaded);
    // Testnet accounts are pre-loaded with USDT.
    EXPECT_GT(checker.balance().usdtFreeQuantityTicks, 0LL)
        << "Testnet account should have USDT balance";
}
