#include <gtest/gtest.h>

// BrokerIntegrationTests.cpp — Phase 6.8: live REST tests against Binance testnet.
//
// ALL tests in this file check for testnet credentials at the start and skip
// via GTEST_SKIP() when not available.  This file is compiled into the
// 'broker_integration_tests' target (separate from engine_tests).
//
// To run: provide /tmp/binance_testnet_config.json with testnet credentials,
// then: cd build && ./broker_integration_tests

#include "broker/inc/BinanceAuthenticator.hpp"
#include "broker/inc/BinanceOrderRestClient.hpp"
#include "broker/inc/StartupSafety.hpp"
#include "exchange/inc/BinanceRulesVenue.hpp"
#include "exchange/inc/ExchangeRulesGuard.hpp"
#include "network/inc/HttpRestClient.hpp"

#include <cstdio>
#include <string>

using namespace arbitrage::broker;
using namespace arbitrage::exchange;
using namespace arbitrage::network;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static constexpr const char* kTestnetCredentials = "/tmp/binance_testnet_config.json";

[[nodiscard]] static bool credentialsAvailable() noexcept
{
    const BinanceAuthenticator auth{ kTestnetCredentials };
    return auth.isLoaded() && auth.isTestnet();
}

// A single loaded authenticator shared across tests.
// Constructed once in setUpTestSuite to avoid repeated file reads.
struct TestnetFixture : public ::testing::Test
{
    static BinanceAuthenticator* auth;
    static BinanceOrderRestClient* client;

    static void SetUpTestSuite()
    {
        if (!credentialsAvailable())
            return;
        auth   = new BinanceAuthenticator{ kTestnetCredentials };
        client = new BinanceOrderRestClient{ *auth, true /*testnet*/, 10'000 };
    }

    static void TearDownTestSuite()
    {
        delete client;
        delete auth;
        client = nullptr;
        auth   = nullptr;
    }
};

BinanceAuthenticator*   TestnetFixture::auth   = nullptr;
BinanceOrderRestClient* TestnetFixture::client = nullptr;

// ---------------------------------------------------------------------------
// 6.8.1 — Connectivity
// ---------------------------------------------------------------------------

TEST_F(TestnetFixture, Ping_TestnetIsReachable)
{
    if (!credentialsAvailable())
        GTEST_SKIP() << "No testnet credentials at " << kTestnetCredentials;

    HttpRestClient httpClient;
    const auto response = httpClient.get("testnet.binance.vision", "/api/v3/ping");
    EXPECT_EQ(response.statusCode, 200)
        << "Binance testnet /api/v3/ping must return HTTP 200";
}

TEST_F(TestnetFixture, ServerTime_IsReasonable)
{
    if (!credentialsAvailable())
        GTEST_SKIP() << "No testnet credentials at " << kTestnetCredentials;

    HttpRestClient httpClient;
    const auto response = httpClient.get("testnet.binance.vision", "/api/v3/time");
    EXPECT_EQ(response.statusCode, 200);
    EXPECT_NE(response.body.find("serverTime"), std::string::npos)
        << "Response must contain 'serverTime' field";
}

// ---------------------------------------------------------------------------
// 6.8.2 — Signing
// ---------------------------------------------------------------------------

TEST_F(TestnetFixture, SignedRequest_ReturnsNot401)
{
    if (!credentialsAvailable())
        GTEST_SKIP() << "No testnet credentials at " << kTestnetCredentials;

    // A signed request to /api/v3/openOrders with no symbol returns all open orders.
    // If signing is correct, the response is 200.  If signing is wrong, it is 401.
    std::string queryParams;
    ASSERT_TRUE(auth->signQueryString(queryParams))
        << "signQueryString must succeed with loaded credentials";

    std::string path = "/api/v3/openOrders?";
    path += queryParams;

    HttpRestClient httpClient;
    // We send directly without the full BinanceOrderRestClient to verify signing only.
    const auto response = httpClient.get("testnet.binance.vision", path);
    EXPECT_NE(response.statusCode, 401)
        << "Signing must not produce a 401 (Unauthorized) response";
    EXPECT_NE(response.statusCode, -1)
        << "Network call must not fail completely";
}

// ---------------------------------------------------------------------------
// 6.8.3 — Exchange rules (public endpoint: no credentials needed)
// ---------------------------------------------------------------------------

TEST(LiveExchangeRules, TheRealExchangeVerifiesAndYieldsUsableScalesAndLimits)
{
    // api.binance.com and its public market-data mirror serve the same exchangeInfo.
    for (const char* host : { "api.binance.com", "data-api.binance.vision" })
    {
        ExchangeRulesGuard guard{ makeBinanceRulesVenue(host, host), RulesVenue{}, RulesGuardConfig{ .startupAttempts = 1 } };
        const StartupResult result = guard.initialize(/*installProcessPrecision=*/false);
        if (result == StartupResult::Unavailable)
            continue;   // host not reachable from here; try the next one

        ASSERT_EQ(result, StartupResult::Ready) << host;
        EXPECT_TRUE(guard.isTradingAllowed());
        EXPECT_TRUE(guard.rules().table.isValid());
        for (const SymbolId symbol : { SymbolId::BtcUsdt, SymbolId::EthUsdt, SymbolId::EthBtc })
        {
            EXPECT_TRUE(guard.rules().limitsFor(symbol).valid) << host;
            EXPECT_GE(guard.rules().limitsFor(symbol).stepLots, 1) << host;
        }
        return;
    }
    GTEST_SKIP() << "no Binance exchangeInfo endpoint reachable";
}

// ---------------------------------------------------------------------------
// 6.8.4 — Startup Safety
// ---------------------------------------------------------------------------

TEST_F(TestnetFixture, StartupSafety_CancelAll_NoOpenOrders_Succeeds)
{
    if (!credentialsAvailable())
        GTEST_SKIP() << "No testnet credentials at " << kTestnetCredentials;

    // On a clean testnet account there should be no open orders.
    const StartupSafetyResult result = runStartupSafety(*client);

    EXPECT_TRUE(result.success)
        << "Startup safety must succeed when exchange is reachable";
    EXPECT_FALSE(result.hadOrphanedOrders)
        << "Expected no orphaned orders on a fresh testnet run";
    EXPECT_EQ(result.btcUsdtCancelCount, 0u);
    EXPECT_EQ(result.ethUsdtCancelCount, 0u);
    EXPECT_EQ(result.ethBtcCancelCount,  0u);
}

// ---------------------------------------------------------------------------
// 6.8.5 — Order submission (smallest valid quantity)
// ---------------------------------------------------------------------------

TEST_F(TestnetFixture, SubmitMarketOrder_BTCUSDT_Buy_Succeeds)
{
    if (!credentialsAvailable())
        GTEST_SKIP() << "No testnet credentials at " << kTestnetCredentials;

    // Minimum order: 0.00001 BTC = 1 lot on BTCUSDT.
    // On testnet this uses fake funds.
    OrderRequest request{};
    request.symbolId     = SymbolId::BtcUsdt;
    request.side         = OrderSide::Buy;
    request.quantityLots = 1LL;  // 0.00001 BTC
    request.clientOrderId = 0u;  // will be overwritten in production by rdtsc

    const OrderResult result = client->submitMarketOrder(request);

    // On testnet with valid credentials, the order should fill or be rejected
    // for insufficient balance — but NOT return LocalError (network failure).
    EXPECT_NE(result.status, OrderStatus::LocalError)
        << "Market order must reach the exchange (not LocalError)";

    std::printf("[integration] BTCUSDT BUY 0.00001 → status=%d exchangeOrderId=%llu\n",
                static_cast<int>(result.status),
                static_cast<unsigned long long>(result.exchangeOrderId));
}
