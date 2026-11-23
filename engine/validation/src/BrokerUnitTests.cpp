#include <gtest/gtest.h>

// OpenSSL — needed to compute expected HMAC independently in tests.
#include <openssl/hmac.h>
#include <openssl/evp.h>

#include "broker/inc/BinanceAuthenticator.hpp"
#include "broker/inc/OrderTypes.hpp"

// BrokerUnitTests.cpp — GTest suite for Phase 5 broker components.
//
// Sub-phases covered so far:
//   5.1 OrderTypes
//   5.2 BinanceAuthenticator

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

using namespace arbitrage::broker;
using namespace arbitrage::exchange;

// ---------------------------------------------------------------------------
// Helper: compute HMAC-SHA256 hex string directly via OpenSSL.
// Used in tests as the ground-truth reference to compare against.
// ---------------------------------------------------------------------------
static std::string computeHmacSha256Hex(const std::string& key,
                                         const std::string& message) noexcept
{
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int  digestLength = 0u;

    HMAC(EVP_sha256(),
         reinterpret_cast<const unsigned char*>(key.data()),
         static_cast<int>(key.size()),
         reinterpret_cast<const unsigned char*>(message.data()),
         static_cast<int>(message.size()),
         digest,
         &digestLength);

    static constexpr char kHex[] = "0123456789abcdef";
    std::string hexResult;
    hexResult.reserve(digestLength * 2u);
    for (unsigned int byteIndex = 0u; byteIndex < digestLength; ++byteIndex)
    {
        hexResult += kHex[(digest[byteIndex] >> 4u) & 0x0fu];
        hexResult += kHex[digest[byteIndex] & 0x0fu];
    }
    return hexResult;
}

// Helper: write a temp config file and return its path.
static std::string writeTempConfig(const char* apiKey,
                                    const char* apiSecret,
                                    bool        useTestnet,
                                    const char* filePath) noexcept
{
    std::ofstream configFile{ filePath };
    if (!configFile.is_open())
        return {};
    configFile << "{ \"apiKey\": \"" << apiKey
               << "\", \"apiSecret\": \"" << apiSecret
               << "\", \"useTestnet\": " << (useTestnet ? "true" : "false")
               << " }";
    return std::string{ filePath };
}

// ===========================================================================
// Sub-Phase 5.1 — OrderTypes
// ===========================================================================

TEST(OrderTypes, OrderRequestIsTriviallyCopiable)
{
    static_assert(std::is_trivially_copyable_v<OrderRequest>);
    SUCCEED();
}

TEST(OrderTypes, OrderFillIsTriviallyCopiable)
{
    static_assert(std::is_trivially_copyable_v<OrderFill>);
    SUCCEED();
}

TEST(OrderTypes, OrderResultIsTriviallyCopiable)
{
    static_assert(std::is_trivially_copyable_v<OrderResult>);
    SUCCEED();
}

TEST(OrderTypes, OrderFillSizeIs24Bytes)
{
    EXPECT_EQ(sizeof(OrderFill), 24u);
}

TEST(OrderTypes, OrderResultSizeIs256Bytes)
{
    EXPECT_EQ(sizeof(OrderResult), 256u);
}

TEST(OrderTypes, DefaultOrderRequestHasZeroQuantity)
{
    const OrderRequest request{};
    EXPECT_EQ(request.quantityLots, 0LL);
    EXPECT_EQ(request.clientOrderId, 0u);
}

TEST(OrderTypes, DefaultOrderResultStatusIsLocalError)
{
    const OrderResult result{};
    EXPECT_EQ(result.status, OrderStatus::LocalError);
    EXPECT_EQ(result.fillCount, 0u);
    EXPECT_EQ(result.executedQuantityLots, 0LL);
}

TEST(OrderTypes, OrderResultHoldsEightFills)
{
    EXPECT_EQ(kMaxFillsPerOrder, 8u);
    OrderResult result{};
    result.fills[0].fillPriceTicks = 6'000'000LL;
    result.fills[7].fillPriceTicks = 6'010'000LL;
    EXPECT_EQ(result.fills[0].fillPriceTicks, 6'000'000LL);
    EXPECT_EQ(result.fills[7].fillPriceTicks, 6'010'000LL);
}

// ===========================================================================
// Sub-Phase 5.2 — BinanceAuthenticator
// ===========================================================================

TEST(BinanceAuthenticator, MissingConfigFile_IsLoadedReturnsFalse)
{
    const BinanceAuthenticator auth{
        "/tmp/broker_test_nonexistent_config_xyzzy.json" };
    EXPECT_FALSE(auth.isLoaded());
}

TEST(BinanceAuthenticator, ValidConfig_IsLoadedReturnsTrue)
{
    const char* filePath = "/tmp/broker_test_valid_config.json";
    ASSERT_FALSE(writeTempConfig(
        "test_api_key_abc", "test_secret_key_xyz", true, filePath).empty());

    const BinanceAuthenticator auth{ filePath };
    std::remove(filePath);

    EXPECT_TRUE(auth.isLoaded());
    EXPECT_EQ(auth.apiKey(), "test_api_key_abc");
    EXPECT_TRUE(auth.isTestnet());
}

TEST(BinanceAuthenticator, MainnetFlag_IsTestnetReturnsFalse)
{
    const char* filePath = "/tmp/broker_test_mainnet_config.json";
    ASSERT_FALSE(writeTempConfig(
        "key", "secret", false, filePath).empty());

    const BinanceAuthenticator auth{ filePath };
    std::remove(filePath);

    ASSERT_TRUE(auth.isLoaded());
    EXPECT_FALSE(auth.isTestnet());
}

TEST(BinanceAuthenticator, SignQueryString_ReturnsFalse_WhenNotLoaded)
{
    const BinanceAuthenticator auth{ "/tmp/nonexistent.json" };
    ASSERT_FALSE(auth.isLoaded());

    std::string queryString = "symbol=BTCUSDT&side=BUY";
    const bool signed_ = auth.signQueryString(queryString, 1234567890000u);

    EXPECT_FALSE(signed_);
    // Query string must be unmodified when signing fails.
    EXPECT_EQ(queryString, "symbol=BTCUSDT&side=BUY");
}

TEST(BinanceAuthenticator, SignQueryString_AppendsTimestampAndSignature)
{
    const char* filePath = "/tmp/broker_test_signing_config.json";
    ASSERT_FALSE(writeTempConfig("myApiKey", "myApiSecret", true, filePath).empty());

    const BinanceAuthenticator auth{ filePath };
    std::remove(filePath);

    ASSERT_TRUE(auth.isLoaded());

    std::string queryString = "symbol=BTCUSDT&side=BUY&type=MARKET&quantity=100";
    const bool signed_ = auth.signQueryString(queryString, 1733000000000u);

    EXPECT_TRUE(signed_);
    EXPECT_NE(queryString.find("&timestamp=1733000000000"), std::string::npos)
        << "timestamp parameter must be appended";
    EXPECT_NE(queryString.find("&signature="), std::string::npos)
        << "signature parameter must be appended";
}

TEST(BinanceAuthenticator, SignQueryString_SignatureMatchesManualHmac)
{
    // Verify the signature value against an independent HMAC-SHA256 computation.
    // This is the ground-truth test: same input → same output.
    const char* filePath = "/tmp/broker_test_hmac_config.json";
    const char* testApiSecret = "test_secret_for_hmac_verification_12345";
    ASSERT_FALSE(writeTempConfig("dummy_key", testApiSecret, true, filePath).empty());

    const BinanceAuthenticator auth{ filePath };
    std::remove(filePath);

    ASSERT_TRUE(auth.isLoaded());

    const std::string baseQueryString = "symbol=ETHUSDT&side=BUY&type=MARKET&quantity=50";
    const uint64_t timestampMs = 1733100000000u;

    // What signQueryString will sign:
    // baseQueryString + "&timestamp=" + timestampMs
    const std::string expectedSignedMessage =
        baseQueryString + "&timestamp=1733100000000";

    // Compute expected signature independently.
    const std::string expectedSignature =
        computeHmacSha256Hex(testApiSecret, expectedSignedMessage);

    // Now call the authenticator.
    std::string queryString = baseQueryString;
    ASSERT_TRUE(auth.signQueryString(queryString, timestampMs));

    // Extract the signature value from the result.
    const std::size_t sigPos = queryString.find("&signature=");
    ASSERT_NE(sigPos, std::string::npos);
    const std::string actualSignature = queryString.substr(sigPos + 11u);

    EXPECT_EQ(actualSignature, expectedSignature)
        << "HMAC-SHA256 signature must match the independently computed value";
    // SHA-256 hex signature is always 64 characters.
    EXPECT_EQ(actualSignature.size(), 64u);
}

TEST(BinanceAuthenticator, SignQueryString_DifferentInputsDifferentSignatures)
{
    const char* filePath = "/tmp/broker_test_unique_sigs_config.json";
    ASSERT_FALSE(writeTempConfig("k", "secret", true, filePath).empty());

    const BinanceAuthenticator auth{ filePath };
    std::remove(filePath);

    ASSERT_TRUE(auth.isLoaded());

    std::string queryA = "symbol=BTCUSDT&side=BUY";
    std::string queryB = "symbol=ETHUSDT&side=SELL";
    auth.signQueryString(queryA, 1000u);
    auth.signQueryString(queryB, 1000u);

    // Extract signatures.
    const auto sigA = queryA.substr(queryA.find("&signature=") + 11u);
    const auto sigB = queryB.substr(queryB.find("&signature=") + 11u);

    EXPECT_NE(sigA, sigB)
        << "different query strings must produce different signatures";
}

TEST(BinanceAuthenticator, SignQueryString_EmptyInput_NoLeadingAmpersand)
{
    // Some Binance endpoints (e.g. GET /api/v3/account) have no query params
    // before the timestamp.  Signing an empty string must produce
    // "timestamp=..." not "&timestamp=..." (leading & → HTTP 400).
    const char* filePath = "/tmp/broker_test_empty_qs_config.json";
    ASSERT_FALSE(writeTempConfig("k", "secret", true, filePath).empty());

    const BinanceAuthenticator auth{ filePath };
    std::remove(filePath);

    ASSERT_TRUE(auth.isLoaded());

    std::string queryString;
    ASSERT_TRUE(auth.signQueryString(queryString, 9999u));

    EXPECT_EQ(queryString[0], 't')
        << "empty input: signed string must start with 'timestamp=', not '&timestamp='";
    EXPECT_EQ(queryString.substr(0, 10), "timestamp=");
}

// ===========================================================================
// Sub-Phase 5.3 — RateLimiter
// ===========================================================================

#include "broker/inc/RateLimiter.hpp"

using namespace std::chrono;

// Injectable mock clock for deterministic time-based tests.
namespace {
    static std::chrono::steady_clock::time_point gMockTime =
        std::chrono::steady_clock::now();

    std::chrono::steady_clock::time_point mockClock() noexcept
    {
        return gMockTime;
    }
    void advanceMockClockSeconds(int64_t secs) noexcept
    {
        gMockTime += std::chrono::seconds{ secs };
    }
}

TEST(RateLimiter, NewLimiter_CanSendOrderImmediately)
{
    gMockTime = std::chrono::steady_clock::now();
    RateLimiter limiter{ mockClock };
    EXPECT_TRUE(limiter.canSendOrder());
    EXPECT_EQ(limiter.totalOrdersThrottled(), 0u);
}

TEST(RateLimiter, TenOrdersInOneSec_EleventhIsThrottled)
{
    gMockTime = std::chrono::steady_clock::now();
    RateLimiter limiter{ mockClock };

    for (uint32_t orderIndex = 0u; orderIndex < 10u; ++orderIndex)
    {
        ASSERT_TRUE(limiter.canSendOrder()) << "order " << orderIndex;
        limiter.recordOrderSent();
    }

    EXPECT_FALSE(limiter.canSendOrder());
    EXPECT_GE(limiter.totalOrdersThrottled(), 1u);
}

TEST(RateLimiter, AfterOneSecondWindow_CanSendAgain)
{
    gMockTime = std::chrono::steady_clock::now();
    RateLimiter limiter{ mockClock };

    for (uint32_t orderIndex = 0u; orderIndex < 10u; ++orderIndex)
    {
        ASSERT_TRUE(limiter.canSendOrder());
        limiter.recordOrderSent();
    }
    ASSERT_FALSE(limiter.canSendOrder());

    advanceMockClockSeconds(2);
    EXPECT_TRUE(limiter.canSendOrder());
}

TEST(RateLimiter, BackoffPeriod_CannotSendDuringBackoff)
{
    gMockTime = std::chrono::steady_clock::now();
    RateLimiter limiter{ mockClock };

    ASSERT_TRUE(limiter.canSendOrder());
    limiter.onRateLimitHit(5u);

    EXPECT_FALSE(limiter.canSendOrder());
    EXPECT_GE(limiter.totalOrdersThrottled(), 1u);
}

TEST(RateLimiter, AfterBackoffExpires_CanSendAgain)
{
    gMockTime = std::chrono::steady_clock::now();
    RateLimiter limiter{ mockClock };

    limiter.onRateLimitHit(3u);
    ASSERT_FALSE(limiter.canSendOrder());

    advanceMockClockSeconds(4);
    EXPECT_TRUE(limiter.canSendOrder());
}

TEST(RateLimiter, ThrottleCountAccumulates)
{
    gMockTime = std::chrono::steady_clock::now();
    RateLimiter limiter{ mockClock };

    limiter.onRateLimitHit(60u);
    for (uint32_t callIndex = 0u; callIndex < 5u; ++callIndex)
        limiter.canSendOrder();

    EXPECT_EQ(limiter.totalOrdersThrottled(), 5u);
}

// ===========================================================================
// Sub-Phase 5.4 — BinanceOrderRestClient (offline — parsing only)
// ===========================================================================

// Real REST calls require testnet credentials; tested in LiveValidation (5.10).

TEST(BinanceOrderRestClient, OrderStatus_AllValuesAreDistinct)
{
    EXPECT_NE(static_cast<uint8_t>(OrderStatus::New),
              static_cast<uint8_t>(OrderStatus::Filled));
    EXPECT_NE(static_cast<uint8_t>(OrderStatus::Filled),
              static_cast<uint8_t>(OrderStatus::Rejected));
    EXPECT_NE(static_cast<uint8_t>(OrderStatus::Cancelled),
              static_cast<uint8_t>(OrderStatus::LocalError));
}

TEST(BinanceOrderRestClient, OrderRequest_DefaultClientIdIsZero)
{
    const OrderRequest request{};
    EXPECT_EQ(request.clientOrderId, 0u);
    EXPECT_EQ(request.quantityLots,  0LL);
}

// ===========================================================================
// Sub-Phase 5.5 — KillSwitch
// ===========================================================================

#include "broker/inc/KillSwitch.hpp"

TEST(KillSwitch, DefaultState_IsTradingAllowed)
{
    KillSwitch ks{ nullptr, KillSwitch::RiskLimits{} };
    EXPECT_TRUE(ks.isTradingAllowed());
    EXPECT_FALSE(ks.isTriggered());
}

TEST(KillSwitch, TriggerKillSwitch_BlocksTrading)
{
    KillSwitch ks{ nullptr, KillSwitch::RiskLimits{} };
    ks.triggerKillSwitch();
    EXPECT_FALSE(ks.isTradingAllowed());
    EXPECT_TRUE(ks.isTriggered());
}

TEST(KillSwitch, InventoryTracking_BuyThenPartialSell)
{
    KillSwitch ks{ nullptr, KillSwitch::RiskLimits{} };
    ks.updateInventory(arbitrage::exchange::SymbolId::EthUsdt, +100'000LL, 0LL);
    EXPECT_EQ(ks.ethInventoryLots(), +100'000LL);
    ks.updateInventory(arbitrage::exchange::SymbolId::EthUsdt, -50'000LL, 0LL);
    EXPECT_EQ(ks.ethInventoryLots(), +50'000LL);
    EXPECT_EQ(ks.btcInventoryLots(), 0LL);
}

TEST(KillSwitch, InventoryTracking_EthBtcLegUpdatesEthInventory)
{
    KillSwitch ks{ nullptr, KillSwitch::RiskLimits{} };
    ks.updateInventory(arbitrage::exchange::SymbolId::EthBtc, -30'000LL, 0LL);
    EXPECT_EQ(ks.ethInventoryLots(), -30'000LL);
}

TEST(KillSwitch, PnLAccumulation_IsCorrect)
{
    KillSwitch ks{ nullptr, KillSwitch::RiskLimits{} };
    ks.updateInventory(arbitrage::exchange::SymbolId::BtcUsdt, 0LL, +500LL);
    ks.updateInventory(arbitrage::exchange::SymbolId::EthUsdt, 0LL, -200LL);
    EXPECT_EQ(ks.cumulativePnlUsdtTicks(), +300LL);
}

TEST(KillSwitch, MaxEthInventoryBreached_TriggersKillSwitch)
{
    KillSwitch::RiskLimits limits;
    limits.maximumEthInventoryLots = 10'000LL;
    KillSwitch ks{ nullptr, limits };
    ASSERT_TRUE(ks.isTradingAllowed());
    ks.updateInventory(arbitrage::exchange::SymbolId::EthUsdt, +20'000LL, 0LL);
    EXPECT_TRUE(ks.isTriggered());
    EXPECT_FALSE(ks.isTradingAllowed());
}

TEST(KillSwitch, DrawdownLimitBreached_TriggersKillSwitch)
{
    KillSwitch::RiskLimits limits;
    limits.maximumDrawdownUsdtTicks = 1'000LL;
    KillSwitch ks{ nullptr, limits };
    ASSERT_TRUE(ks.isTradingAllowed());
    ks.updateInventory(arbitrage::exchange::SymbolId::BtcUsdt, 0LL, -1'500LL);
    EXPECT_TRUE(ks.isTriggered());
    EXPECT_FALSE(ks.isTradingAllowed());
}

TEST(KillSwitch, ZeroDrawdownLimit_DoesNotAutoTrigger)
{
    KillSwitch::RiskLimits limits;
    limits.maximumDrawdownUsdtTicks = 0LL;
    KillSwitch ks{ nullptr, limits };
    ks.updateInventory(arbitrage::exchange::SymbolId::BtcUsdt, 0LL, -1'000'000LL);
    EXPECT_FALSE(ks.isTriggered());
}

TEST(KillSwitch, EmergencyCancelAll_WithNullClient_DoesNotCrash)
{
    KillSwitch ks{ nullptr, KillSwitch::RiskLimits{} };
    ks.executeEmergencyCancelAll();  // must not crash with null client
    EXPECT_TRUE(ks.isTriggered());
}

// ===========================================================================
// Sub-Phase 5.6 — LegRiskStateMachine
// ===========================================================================

#include "broker/inc/LegRiskStateMachine.hpp"
#include "book/inc/CrossRateSnapshot.hpp"

using namespace arbitrage::book;
using namespace arbitrage::strategy;

namespace {

// Profitable Direction A opportunity: USDT → ETH → BTC → USDT.
TriangularOpportunity makeProfitableOpportunityA() noexcept
{
    TriangularOpportunity opp;
    opp.direction                = TradeDirection::AToB;
    opp.grossRatioExcess         = 5'000'000LL;
    opp.netProfitBasisPoints     = 20LL;
    opp.maximumNotionalUsdtTicks = 10'000LL;  // $100 expressed as USDT ticks
    opp.captureTimestampTicks    = 0u;
    return opp;
}

// Profitable Direction B opportunity: BTC → ETH → USDT → BTC.
TriangularOpportunity makeProfitableOpportunityB() noexcept
{
    TriangularOpportunity opp;
    opp.direction                = TradeDirection::BToA;
    opp.grossRatioExcess         = 5'000'000LL;
    opp.netProfitBasisPoints     = 20LL;
    opp.maximumNotionalUsdtTicks = 10'000LL;
    opp.captureTimestampTicks    = 0u;
    return opp;
}

// Realistic top-of-book snapshot.
CrossRateSnapshot makeTestSnapshot() noexcept
{
    CrossRateSnapshot snap;
    snap.btcUsdtBestAskPriceTicks   = 6'000'000LL;  // $60,000 × kPriceFactor_BtcUsdt (100)
    snap.btcUsdtBestBidPriceTicks   = 5'999'900LL;
    snap.btcUsdtBestAskQuantityLots = 100'000LL;    // 1 BTC in lots
    snap.btcUsdtBestBidQuantityLots = 100'000LL;
    snap.ethUsdtBestAskPriceTicks   =   300'000LL;  // $3,000 × kPriceFactor_EthUsdt (100)
    snap.ethUsdtBestBidPriceTicks   =   299'900LL;
    snap.ethUsdtBestAskQuantityLots = 1'000'000LL;  // 100 ETH in lots
    snap.ethUsdtBestBidQuantityLots = 1'000'000LL;
    snap.ethBtcBestAskPriceTicks    =    50'000LL;  // 0.05 BTC × kPriceFactor_EthBtc (1e6)
    snap.ethBtcBestBidPriceTicks    =    49'900LL;
    snap.ethBtcBestAskQuantityLots  = 1'000'000LL;
    snap.ethBtcBestBidQuantityLots  = 1'000'000LL;
    snap.allSymbolsSynchronized     = true;
    return snap;
}

// Build an OrderResult that looks like a successful market-order fill.
OrderResult makeFilledResult(int64_t executedLots, int64_t cumulativeQuoteQtyTicks) noexcept
{
    OrderResult result;
    result.status                      = OrderStatus::Filled;
    result.executedQuantityLots        = executedLots;
    result.cumulativeQuoteQuantityTicks = cumulativeQuoteQtyTicks;
    result.exchangeOrderId             = 42'001u;
    result.transactionTimestampMs      = 1'733'000'000'000u;
    return result;
}

// Build an OrderResult that looks like a rejection with no execution.
OrderResult makeRejectedResult() noexcept
{
    OrderResult result;
    result.status = OrderStatus::Rejected;
    return result;
}

}  // anonymous namespace

// ---------------------------------------------------------------------------
// Basic state and lifecycle
// ---------------------------------------------------------------------------

TEST(LegRiskStateMachine, DefaultState_IsIdle_ZeroInventory)
{
    LegRiskStateMachine machine;
    EXPECT_EQ(machine.state(), LegRiskStateMachine::State::Idle);
    EXPECT_TRUE(machine.isIdle());
    EXPECT_FALSE(machine.needsOrderSubmission());
    EXPECT_EQ(machine.netEthInventoryLots(), 0LL);
    EXPECT_EQ(machine.netBtcInventoryLots(), 0LL);
    EXPECT_EQ(machine.realizedPnlUsdtTicks(), 0LL);
    EXPECT_EQ(machine.attemptSequenceNumber(), 0u);
}

TEST(LegRiskStateMachine, Attempt_ProfitableOpportunity_TransitionsToLeg1Pending)
{
    LegRiskStateMachine machine;
    EXPECT_TRUE(machine.attempt(makeProfitableOpportunityA(), makeTestSnapshot()));
    EXPECT_EQ(machine.state(), LegRiskStateMachine::State::Leg1Pending);
    EXPECT_TRUE(machine.needsOrderSubmission());
    EXPECT_EQ(machine.attemptSequenceNumber(), 1u);
}

TEST(LegRiskStateMachine, Attempt_UnprofitableOpportunity_ReturnsFalse_StaysIdle)
{
    LegRiskStateMachine machine;
    TriangularOpportunity unprofitable{};  // default: direction==None, profit==0
    EXPECT_FALSE(machine.attempt(unprofitable, makeTestSnapshot()));
    EXPECT_TRUE(machine.isIdle());
}

TEST(LegRiskStateMachine, Attempt_WhileInProgress_ReturnsFalse)
{
    LegRiskStateMachine machine;
    ASSERT_TRUE(machine.attempt(makeProfitableOpportunityA(), makeTestSnapshot()));
    EXPECT_FALSE(machine.attempt(makeProfitableOpportunityA(), makeTestSnapshot()));
}

// ---------------------------------------------------------------------------
// Leg 1 sizing — Direction A
// ---------------------------------------------------------------------------

TEST(LegRiskStateMachine, Leg1_DirectionA_BuildsEthUsdtBuyRequest_CorrectQuantity)
{
    LegRiskStateMachine machine;
    ASSERT_TRUE(machine.attempt(makeProfitableOpportunityA(), makeTestSnapshot()));

    const OrderRequest& req = machine.currentOrderRequest();
    EXPECT_EQ(req.symbolId, SymbolId::EthUsdt);
    EXPECT_EQ(req.side, OrderSide::Buy);
    // ETH lots = 10,000 ticks × 10,000 lots/ETH / 300,000 ticks/ETH = 333.
    EXPECT_EQ(req.quantityLots, 333LL);
}

// ---------------------------------------------------------------------------
// Direction A: Leg 1 reject → Idle
// ---------------------------------------------------------------------------

TEST(LegRiskStateMachine, Leg1Reject_TransitionsToIdle_ZeroInventory)
{
    LegRiskStateMachine machine;
    ASSERT_TRUE(machine.attempt(makeProfitableOpportunityA(), makeTestSnapshot()));

    machine.onOrderResult(makeRejectedResult());

    EXPECT_TRUE(machine.isIdle());
    EXPECT_FALSE(machine.needsOrderSubmission());
    EXPECT_EQ(machine.netEthInventoryLots(), 0LL);
    EXPECT_EQ(machine.netBtcInventoryLots(), 0LL);
}

// ---------------------------------------------------------------------------
// Direction A: Leg 1 fill → Leg 2 pending
// ---------------------------------------------------------------------------

TEST(LegRiskStateMachine, Leg1Fill_DirectionA_TransitionsToLeg2Pending_UpdatesEthInventory)
{
    LegRiskStateMachine machine;
    ASSERT_TRUE(machine.attempt(makeProfitableOpportunityA(), makeTestSnapshot()));

    // Bought 333 ETH lots, spent 100,000 USDT ticks.
    machine.onOrderResult(makeFilledResult(333LL, 100'000LL));

    EXPECT_EQ(machine.state(), LegRiskStateMachine::State::Leg2Pending);
    EXPECT_EQ(machine.netEthInventoryLots(), 333LL);
    EXPECT_EQ(machine.netBtcInventoryLots(), 0LL);

    // Leg 2 should be SELL ETHBTC with the exact ETH lots from leg 1.
    const OrderRequest& leg2 = machine.currentOrderRequest();
    EXPECT_EQ(leg2.symbolId, SymbolId::EthBtc);
    EXPECT_EQ(leg2.side, OrderSide::Sell);
    EXPECT_EQ(leg2.quantityLots, 333LL);
}

// ---------------------------------------------------------------------------
// Direction A: Leg 2 reject → Unwinding (sell ETH back)
// ---------------------------------------------------------------------------

TEST(LegRiskStateMachine, Leg2Reject_DirectionA_TransitionsToUnwinding_SellEthUsdt)
{
    LegRiskStateMachine machine;
    ASSERT_TRUE(machine.attempt(makeProfitableOpportunityA(), makeTestSnapshot()));

    machine.onOrderResult(makeFilledResult(333LL, 100'000LL));  // leg 1 fills
    ASSERT_EQ(machine.state(), LegRiskStateMachine::State::Leg2Pending);

    machine.onOrderResult(makeRejectedResult());  // leg 2 rejected

    EXPECT_EQ(machine.state(), LegRiskStateMachine::State::Unwinding);
    EXPECT_TRUE(machine.needsOrderSubmission());

    const OrderRequest& unwind = machine.currentOrderRequest();
    EXPECT_EQ(unwind.symbolId, SymbolId::EthUsdt);
    EXPECT_EQ(unwind.side, OrderSide::Sell);
    EXPECT_EQ(unwind.quantityLots, 333LL);
}

// ---------------------------------------------------------------------------
// Direction A: Unwind fills → UnwindComplete, zero inventory, negative PnL
// ---------------------------------------------------------------------------

TEST(LegRiskStateMachine, UnwindFill_DirectionA_UnwindComplete_ZeroInventory_NegativePnL)
{
    LegRiskStateMachine machine;
    ASSERT_TRUE(machine.attempt(makeProfitableOpportunityA(), makeTestSnapshot()));

    machine.onOrderResult(makeFilledResult(333LL, 100'000LL));  // leg 1
    machine.onOrderResult(makeRejectedResult());                 // leg 2 → Unwinding

    // Unwind: sold 333 ETH, received 99,000 USDT ticks (less than the 100,000 spent).
    machine.onOrderResult(makeFilledResult(333LL, 99'000LL));

    EXPECT_EQ(machine.state(), LegRiskStateMachine::State::UnwindComplete);
    EXPECT_EQ(machine.netEthInventoryLots(), 0LL);
    EXPECT_EQ(machine.netBtcInventoryLots(), 0LL);
    EXPECT_EQ(machine.realizedPnlUsdtTicks(), -1'000LL);  // 99,000 - 100,000
}

// ---------------------------------------------------------------------------
// Direction A: Unwind fails → Aborted (residual ETH position)
// ---------------------------------------------------------------------------

TEST(LegRiskStateMachine, UnwindReject_TransitionsToAborted_ResidualPosition)
{
    LegRiskStateMachine machine;
    ASSERT_TRUE(machine.attempt(makeProfitableOpportunityA(), makeTestSnapshot()));

    machine.onOrderResult(makeFilledResult(333LL, 100'000LL));  // leg 1
    machine.onOrderResult(makeRejectedResult());                 // leg 2 → Unwinding
    machine.onOrderResult(makeRejectedResult());                 // unwind → Aborted

    EXPECT_TRUE(machine.isAborted());
    EXPECT_FALSE(machine.needsOrderSubmission());
    EXPECT_EQ(machine.netEthInventoryLots(), 333LL);  // residual ETH still held
}

// ---------------------------------------------------------------------------
// Direction A: All three legs complete, positive PnL, zero inventory
// ---------------------------------------------------------------------------

TEST(LegRiskStateMachine, AllThreeLegs_DirectionA_Complete_ZeroInventory_PositivePnL)
{
    LegRiskStateMachine machine;
    ASSERT_TRUE(machine.attempt(makeProfitableOpportunityA(), makeTestSnapshot()));

    // Leg 1: BUY ETHUSDT — 333 ETH lots, spent 100,000 USDT ticks.
    machine.onOrderResult(makeFilledResult(333LL, 100'000LL));
    ASSERT_EQ(machine.state(), LegRiskStateMachine::State::Leg2Pending);

    // Leg 2: SELL ETHBTC — sold 333 ETH, received 1 BTC.
    // The ETHBTC quote amount is BTC at the exact 1e-8 scale (1 BTC = 100,000,000).
    machine.onOrderResult(makeFilledResult(333LL, 100'000'000LL));
    ASSERT_EQ(machine.state(), LegRiskStateMachine::State::Leg3Pending);

    // Leg 3 request should be SELL BTCUSDT with the BTC received, in BTC lots.
    const OrderRequest& leg3 = machine.currentOrderRequest();
    EXPECT_EQ(leg3.symbolId, SymbolId::BtcUsdt);
    EXPECT_EQ(leg3.side, OrderSide::Sell);
    EXPECT_EQ(leg3.quantityLots, 100'000LL);  // 1 BTC = 100,000 lots

    // Leg 3: SELL BTCUSDT — sold 100,000 BTC lots, received 101,000 USDT ticks ($1,010).
    machine.onOrderResult(makeFilledResult(100'000LL, 101'000LL));

    EXPECT_TRUE(machine.isComplete());
    EXPECT_EQ(machine.netEthInventoryLots(), 0LL);
    EXPECT_EQ(machine.netBtcInventoryLots(), 0LL);
    // PnL = 101,000 received - 100,000 spent = +1,000 USDT ticks.
    EXPECT_EQ(machine.realizedPnlUsdtTicks(), 1'000LL);
}

// ---------------------------------------------------------------------------
// Direction A: Leg 3 fail → Unwinding (sell BTC), then complete
// ---------------------------------------------------------------------------

TEST(LegRiskStateMachine, Leg3Reject_DirectionA_UnwindsSellBtcUsdt_ZeroInventory)
{
    LegRiskStateMachine machine;
    ASSERT_TRUE(machine.attempt(makeProfitableOpportunityA(), makeTestSnapshot()));

    machine.onOrderResult(makeFilledResult(333LL, 100'000LL));  // leg 1
    machine.onOrderResult(makeFilledResult(333LL, 100'000'000LL)); // leg 2: got 1 BTC
    ASSERT_EQ(machine.state(), LegRiskStateMachine::State::Leg3Pending);

    machine.onOrderResult(makeRejectedResult());  // leg 3 → Unwinding
    ASSERT_EQ(machine.state(), LegRiskStateMachine::State::Unwinding);

    // Unwind must be SELL BTCUSDT with same quantity as leg 3 would have been.
    const OrderRequest& unwind = machine.currentOrderRequest();
    EXPECT_EQ(unwind.symbolId, SymbolId::BtcUsdt);
    EXPECT_EQ(unwind.side, OrderSide::Sell);
    EXPECT_EQ(unwind.quantityLots, 100'000LL);

    // Unwind fills: sold BTC, received less USDT than originally spent.
    machine.onOrderResult(makeFilledResult(100'000LL, 99'000LL));

    EXPECT_EQ(machine.state(), LegRiskStateMachine::State::UnwindComplete);
    EXPECT_EQ(machine.netEthInventoryLots(), 0LL);
    EXPECT_EQ(machine.netBtcInventoryLots(), 0LL);
    EXPECT_EQ(machine.realizedPnlUsdtTicks(), -1'000LL);  // 99,000 - 100,000
}

// ---------------------------------------------------------------------------
// Sequence number increments; Complete auto-resets for next attempt
// ---------------------------------------------------------------------------

TEST(LegRiskStateMachine, Complete_AutoResets_ForNextAttempt)
{
    LegRiskStateMachine machine;
    ASSERT_TRUE(machine.attempt(makeProfitableOpportunityA(), makeTestSnapshot()));

    machine.onOrderResult(makeFilledResult(333LL, 100'000LL));
    machine.onOrderResult(makeFilledResult(333LL, 100'000'000LL));
    machine.onOrderResult(makeFilledResult(100'000LL, 101'000LL));
    ASSERT_TRUE(machine.isComplete());

    // A second attempt should be accepted automatically.
    EXPECT_TRUE(machine.attempt(makeProfitableOpportunityA(), makeTestSnapshot()));
    EXPECT_EQ(machine.state(), LegRiskStateMachine::State::Leg1Pending);
    EXPECT_EQ(machine.attemptSequenceNumber(), 2u);
}

TEST(LegRiskStateMachine, Aborted_BlocksNewAttempt)
{
    LegRiskStateMachine machine;
    ASSERT_TRUE(machine.attempt(makeProfitableOpportunityA(), makeTestSnapshot()));

    machine.onOrderResult(makeFilledResult(333LL, 100'000LL));  // leg 1
    machine.onOrderResult(makeRejectedResult());                 // leg 2 → Unwinding
    machine.onOrderResult(makeRejectedResult());                 // unwind → Aborted

    ASSERT_TRUE(machine.isAborted());
    EXPECT_FALSE(machine.attempt(makeProfitableOpportunityA(), makeTestSnapshot()));
}

// ---------------------------------------------------------------------------
// Direction B: Leg 1 BUY ETHBTC — quantity and BTC deduction
// ---------------------------------------------------------------------------

TEST(LegRiskStateMachine, Leg1_DirectionB_BuildsEthBtcBuyRequest_NonZeroQuantity)
{
    LegRiskStateMachine machine;
    ASSERT_TRUE(machine.attempt(makeProfitableOpportunityB(), makeTestSnapshot()));

    const OrderRequest& req = machine.currentOrderRequest();
    EXPECT_EQ(req.symbolId, SymbolId::EthBtc);
    EXPECT_EQ(req.side, OrderSide::Buy);
    // ETH lots > 0: notional / (BTC price × ETH/BTC price)
    EXPECT_GT(req.quantityLots, 0LL);
}

TEST(LegRiskStateMachine, Leg1Fill_DirectionB_DeductsBtcInventory)
{
    LegRiskStateMachine machine;
    ASSERT_TRUE(machine.attempt(makeProfitableOpportunityB(), makeTestSnapshot()));

    // Bought 555 ETH lots, spending 0.05 BTC = 5,000,000 (exact 1e-8 amount) = 5,000 BTC lots.
    machine.onOrderResult(makeFilledResult(555LL, 5'000'000LL));

    EXPECT_EQ(machine.state(), LegRiskStateMachine::State::Leg2Pending);
    EXPECT_EQ(machine.netEthInventoryLots(), 555LL);
    EXPECT_EQ(machine.netBtcInventoryLots(), -5'000LL);  // BTC spent

    // Leg 2 for Direction B is SELL ETHUSDT.
    const OrderRequest& leg2 = machine.currentOrderRequest();
    EXPECT_EQ(leg2.symbolId, SymbolId::EthUsdt);
    EXPECT_EQ(leg2.side, OrderSide::Sell);
    EXPECT_EQ(leg2.quantityLots, 555LL);
}

TEST(LegRiskStateMachine, Leg2PartialFill_DirectionA_UnwindsResidualEth_NotFullLeg1)
{
    // Leg 1 buys 333 ETH lots.
    // Leg 2 (SELL ETHBTC) only partially fills: 100 of 333 lots execute.
    // The state machine must sell only the 233 residual lots, not the full 333.
    LegRiskStateMachine machine;
    ASSERT_TRUE(machine.attempt(makeProfitableOpportunityA(), makeTestSnapshot()));

    machine.onOrderResult(makeFilledResult(333LL, 100'000LL));  // leg 1: 333 ETH
    ASSERT_EQ(machine.state(), LegRiskStateMachine::State::Leg2Pending);

    // Leg 2 partial: only 100 ETH lots sold, got some BTC.
    OrderResult partialLeg2;
    partialLeg2.status                      = OrderStatus::PartiallyFilled;
    partialLeg2.executedQuantityLots        = 100LL;   // 100 of 333 ETH executed
    partialLeg2.cumulativeQuoteQuantityTicks = 30'000'000LL;   // 0.3 BTC received (exact 1e-8 amount)

    machine.onOrderResult(partialLeg2);

    // State machine must go to Unwinding, not Leg3Pending.
    EXPECT_EQ(machine.state(), LegRiskStateMachine::State::Unwinding);
    EXPECT_TRUE(machine.needsOrderSubmission());

    // Residual ETH = 333 - 100 = 233 lots.
    EXPECT_EQ(machine.netEthInventoryLots(), 233LL);

    // Unwind must sell exactly the 233 residual lots, not the original 333.
    const OrderRequest& unwind = machine.currentOrderRequest();
    EXPECT_EQ(unwind.symbolId, SymbolId::EthUsdt);
    EXPECT_EQ(unwind.side, OrderSide::Sell);
    EXPECT_EQ(unwind.quantityLots, 233LL);  // residual only, not full leg 1
}

// ---------------------------------------------------------------------------
// LocalError on Leg 1 is treated identically to Rejected (no execution)
// ---------------------------------------------------------------------------

TEST(LegRiskStateMachine, Leg1LocalError_TransitionsToIdle_ZeroInventory)
{
    LegRiskStateMachine machine;
    ASSERT_TRUE(machine.attempt(makeProfitableOpportunityA(), makeTestSnapshot()));

    OrderResult localError{};
    localError.status = OrderStatus::LocalError;  // network failure; never reached exchange
    machine.onOrderResult(localError);

    EXPECT_TRUE(machine.isIdle());
    EXPECT_EQ(machine.netEthInventoryLots(), 0LL);
    EXPECT_EQ(machine.netBtcInventoryLots(), 0LL);
}

// ---------------------------------------------------------------------------
// Direction B: all three legs complete, positive PnL in USDT ticks
// ---------------------------------------------------------------------------

TEST(LegRiskStateMachine, AllThreeLegs_DirectionB_Complete_PositivePnL)
{
    LegRiskStateMachine machine;
    ASSERT_TRUE(machine.attempt(makeProfitableOpportunityB(), makeTestSnapshot()));

    // Leg 1: BUY ETHBTC — bought 100,000 ETH lots (10 ETH).
    // Spent 0.5 BTC = 50,000,000 (exact 1e-8 amount) = 50,000 BTC lots.
    machine.onOrderResult(makeFilledResult(100'000LL, 50'000'000LL));
    ASSERT_EQ(machine.state(), LegRiskStateMachine::State::Leg2Pending);
    EXPECT_EQ(machine.netEthInventoryLots(), +100'000LL);
    EXPECT_EQ(machine.netBtcInventoryLots(), -50'000LL);

    // Leg 2: SELL ETHUSDT — sold 100,000 ETH lots, received 3,000,000 USDT ticks ($30,000).
    machine.onOrderResult(makeFilledResult(100'000LL, 3'000'000LL));
    ASSERT_EQ(machine.state(), LegRiskStateMachine::State::Leg3Pending);
    EXPECT_EQ(machine.netEthInventoryLots(), 0LL);

    // Leg 3: BUY BTCUSDT — executed 51,000 BTC lots (slightly > 50,000 spent → profit).
    machine.onOrderResult(makeFilledResult(51'000LL, 0LL));

    EXPECT_TRUE(machine.isComplete());
    EXPECT_EQ(machine.netEthInventoryLots(), 0LL);
    // For Direction B, Complete leaves a positive net BTC delta = profit.
    EXPECT_EQ(machine.netBtcInventoryLots(), +1'000LL);  // 51,000 - 50,000

    // PnL = 1,000 BTC lots × btcUsdtBidSnapshot / btcLot scale.
    // = 1,000 × 5,999,900 / 100,000 = 59,999 USDT ticks.
    EXPECT_GT(machine.realizedPnlUsdtTicks(), 0LL);
    EXPECT_EQ(machine.realizedPnlUsdtTicks(), 59'999LL);
}

// ===========================================================================
// Sub-Phase 5.7 — OrderIoThread (offline, no network)
// ===========================================================================

#include "broker/inc/OrderIoThread.hpp"

TEST(OrderIoThread, DefaultMetrics_AllZero)
{
    const BinanceAuthenticator auth{ "/tmp/oit_test_nonexistent.json" };
    KillSwitch::RiskLimits limits;
    KillSwitch killSwitch{ nullptr, limits };
    OrderIoThread thread{ auth, killSwitch, true };

    EXPECT_EQ(thread.totalAttempts(),  0u);
    EXPECT_EQ(thread.totalCompleted(), 0u);
    EXPECT_EQ(thread.totalUnwound(),   0u);
    EXPECT_EQ(thread.totalAborted(),   0u);
}

TEST(OrderIoThread, KillSwitchTriggered_TryPushSignalReturnsFalse)
{
    const BinanceAuthenticator auth{ "/tmp/oit_test_nonexistent.json" };
    KillSwitch::RiskLimits limits;
    KillSwitch killSwitch{ nullptr, limits };
    OrderIoThread thread{ auth, killSwitch, true };

    killSwitch.triggerKillSwitch();

    TradingSignal signal{};
    signal.opportunity = makeProfitableOpportunityA();
    signal.snapshot    = makeTestSnapshot();

    EXPECT_FALSE(thread.tryPushSignal(signal));
}

TEST(OrderIoThread, RingFull_TryPushSignalReturnsFalse)
{
    const BinanceAuthenticator auth{ "/tmp/oit_test_nonexistent.json" };
    KillSwitch::RiskLimits limits;
    KillSwitch killSwitch{ nullptr, limits };
    OrderIoThread thread{ auth, killSwitch, true };

    TradingSignal signal{};
    signal.opportunity = makeProfitableOpportunityA();
    signal.snapshot    = makeTestSnapshot();

    // Fill the ring to capacity.
    for (std::size_t slotIndex = 0u; slotIndex < OrderIoThread::kRingCapacity; ++slotIndex)
        ASSERT_TRUE(thread.tryPushSignal(signal)) << "slot " << slotIndex;

    // One more push must fail (ring full).
    EXPECT_FALSE(thread.tryPushSignal(signal));
}

TEST(OrderIoThread, TradingSignalIsTriviallyCopyable)
{
    static_assert(std::is_trivially_copyable_v<TradingSignal>);
    SUCCEED();
}

TEST(OrderIoThread, AttemptSummaryIsTriviallyCopyable)
{
    static_assert(std::is_trivially_copyable_v<AttemptSummary>);
    SUCCEED();
}

// ===========================================================================
// Sub-Phase 5.8 — LiveBroker (offline, no network)
// ===========================================================================

#include "broker/inc/LiveBroker.hpp"
#include "validation/inc/RulesTestSupport.hpp"

TEST(LiveBroker, DefaultMetrics_AllZero)
{
    const BinanceAuthenticator auth{ "/tmp/lb_test_nonexistent.json" };
    KillSwitch::RiskLimits limits;
    LiveBroker broker{ auth, limits, true };

    EXPECT_EQ(broker.totalTradesAttempted(), 0u);
    EXPECT_EQ(broker.totalTradesCompleted(), 0u);
    EXPECT_EQ(broker.totalTradesUnwound(),   0u);
    EXPECT_EQ(broker.totalTradesAborted(),   0u);
    EXPECT_EQ(broker.realizedPnlUsdtTicks(), 0LL);
    EXPECT_TRUE(broker.killSwitch().isTradingAllowed());
}

TEST(LiveBroker, AttemptTrade_KillSwitchTriggered_ReturnsFalse_CountUnchanged)
{
    const BinanceAuthenticator auth{ "/tmp/lb_test_nonexistent.json" };
    KillSwitch::RiskLimits limits;
    LiveBroker broker{ auth, limits, true };

    broker.killSwitch().triggerKillSwitch();
    ASSERT_FALSE(broker.killSwitch().isTradingAllowed());

    EXPECT_FALSE(broker.attemptTrade(makeProfitableOpportunityA(), makeTestSnapshot()));
    EXPECT_EQ(broker.totalTradesAttempted(), 0u);
}

TEST(LiveBroker, AttemptTrade_Succeeds_IncrementsTotalAttempted)
{
    const BinanceAuthenticator auth{ "/tmp/lb_test_nonexistent.json" };
    KillSwitch::RiskLimits limits;
    LiveBroker broker{ auth, limits, true };
    arbitrage::test::VerifiedGuard verified;
    broker.setRulesGuard(verified.guard.get());

    EXPECT_TRUE(broker.attemptTrade(makeProfitableOpportunityA(), makeTestSnapshot()));
    EXPECT_EQ(broker.totalTradesAttempted(), 1u);

    EXPECT_TRUE(broker.attemptTrade(makeProfitableOpportunityB(), makeTestSnapshot()));
    EXPECT_EQ(broker.totalTradesAttempted(), 2u);
}

TEST(LiveBroker, AttemptTrade_RingFull_ReturnsFalse)
{
    const BinanceAuthenticator auth{ "/tmp/lb_test_nonexistent.json" };
    KillSwitch::RiskLimits limits;
    limits.maximumTradesPerMinute = 0u;  // unlimited — we're testing ring backpressure
    LiveBroker broker{ auth, limits, true };
    arbitrage::test::VerifiedGuard verified;
    broker.setRulesGuard(verified.guard.get());

    // Fill the signal ring (kRingCapacity = 16).
    for (std::size_t slotIndex = 0u; slotIndex < OrderIoThread::kRingCapacity; ++slotIndex)
        ASSERT_TRUE(broker.attemptTrade(makeProfitableOpportunityA(), makeTestSnapshot()))
            << "slot " << slotIndex;

    // One more push must fail.
    EXPECT_FALSE(broker.attemptTrade(makeProfitableOpportunityA(), makeTestSnapshot()));
}

TEST(LiveBroker, Stop_WithoutStart_DoesNotCrash)
{
    const BinanceAuthenticator auth{ "/tmp/lb_test_nonexistent.json" };
    KillSwitch::RiskLimits limits;
    LiveBroker broker{ auth, limits, true };
    broker.stop();  // thread was never started — must not crash or hang
}
