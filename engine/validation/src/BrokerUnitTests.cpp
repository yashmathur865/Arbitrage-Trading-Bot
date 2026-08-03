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
