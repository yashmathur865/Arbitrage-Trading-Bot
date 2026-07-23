#include <gtest/gtest.h>

#include "network/inc/HttpRestClient.hpp"

#include <string>

// HttpRestClientTests.cpp — validates chunked transfer-encoding decoder,
// HTTP GET error handling, and (where internet is available) live Binance REST.
//
// Offline tests: detail::decodeChunkedBody with known inputs (no network).
// Live tests: skipped automatically when there is no internet access.

using arbitrage::network::HttpResponse;
using arbitrage::network::HttpRestClient;
using arbitrage::network::detail::decodeChunkedBody;

// ---------------------------------------------------------------------------
// Offline — chunked-encoding decoder (no network required)
// ---------------------------------------------------------------------------

TEST(DecodeChunkedBody, SingleChunk)
{
    // "5\r\nHello\r\n0\r\n\r\n"
    const std::string input = "5\r\nHello\r\n0\r\n\r\n";
    EXPECT_EQ(decodeChunkedBody(input), "Hello");
}

TEST(DecodeChunkedBody, MultipleChunks)
{
    // Classic Mozilla example from RFC 7230 §4.1
    const std::string input =
        "7\r\nMozilla\r\n"
        "9\r\nDeveloper\r\n"
        "7\r\nNetwork\r\n"
        "0\r\n\r\n";
    EXPECT_EQ(decodeChunkedBody(input), "MozillaDeveloperNetwork");
}

TEST(DecodeChunkedBody, EmptyBodyFinalChunkOnly)
{
    // Immediate 0-size chunk means an empty response body.
    const std::string input = "0\r\n\r\n";
    EXPECT_EQ(decodeChunkedBody(input), "");
}

TEST(DecodeChunkedBody, HexSizeUsesUpperAndLowerCase)
{
    // Hex size may be uppercase or lowercase per RFC 7230 §4.1.
    const std::string input = "A\r\n0123456789\r\n0\r\n\r\n";
    EXPECT_EQ(decodeChunkedBody(input), "0123456789");

    const std::string inputUpperCase = "a\r\n0123456789\r\n0\r\n\r\n";
    EXPECT_EQ(decodeChunkedBody(inputUpperCase), "0123456789");
}

TEST(DecodeChunkedBody, MalformedInputReturnsEmptyString)
{
    // Invalid hex chunk size → should return empty string, not crash.
    const std::string malformed = "xyz\r\nHello\r\n0\r\n\r\n";
    EXPECT_EQ(decodeChunkedBody(malformed), "");
}

TEST(DecodeChunkedBody, TruncatedInputReturnsEmptyString)
{
    // Chunk claims 10 bytes but only 3 bytes follow — malformed.
    const std::string truncated = "A\r\nabc";
    EXPECT_EQ(decodeChunkedBody(truncated), "");
}

TEST(DecodeChunkedBody, JsonBodyReassemblesCorrectly)
{
    // Simulate a Binance-style JSON response split across two chunks.
    // Chunk sizes must be in hexadecimal (RFC 7230 §4.1).
    const std::string part1   = "{\"lastUpdateId\":12345,\"bids\":[[\"50000.01\",\"0.10\"]]";
    const std::string part2   = ",\"asks\":[[\"50001.00\",\"0.05\"]]}";
    const std::string expected = part1 + part2;

    char hexadecimalChunkSizeBuffer[16];
    std::string input;
    std::snprintf(hexadecimalChunkSizeBuffer, sizeof(hexadecimalChunkSizeBuffer), "%zx", part1.size());
    input += std::string(hexadecimalChunkSizeBuffer) + "\r\n" + part1 + "\r\n";
    std::snprintf(hexadecimalChunkSizeBuffer, sizeof(hexadecimalChunkSizeBuffer), "%zx", part2.size());
    input += std::string(hexadecimalChunkSizeBuffer) + "\r\n" + part2 + "\r\n";
    input += "0\r\n\r\n";

    EXPECT_EQ(decodeChunkedBody(input), expected);
}

// ---------------------------------------------------------------------------
// Offline — pre-connection error handling
// ---------------------------------------------------------------------------

TEST(HttpRestClient, GetInvalidHostnameReturnsErrorStatus)
{
    HttpRestClient client;
    // ".invalid" is a reserved TLD that is guaranteed not to resolve (RFC 2606).
    const HttpResponse response = client.get("this.does.not.exist.invalid", "/test");
    EXPECT_EQ(response.statusCode, -1)
        << "A DNS failure must return statusCode = -1";
    EXPECT_TRUE(response.body.empty())
        << "No body must be returned on connection failure";
}

// ---------------------------------------------------------------------------
// Live — require internet access; skipped automatically if unavailable
// ---------------------------------------------------------------------------

TEST(HttpRestClient, LiveGetBinanceDepthReturnsValidJson)
{
    HttpRestClient client;
    // Request a small snapshot (limit=20) to minimise data transfer.
    const HttpResponse response =
        client.get("api.binance.com", "/api/v3/depth?symbol=BTCUSDT&limit=20");

    if (response.statusCode == -1)
        GTEST_SKIP() << "No internet connectivity — skipping live REST test";

    ASSERT_EQ(response.statusCode, 200)
        << "Expected HTTP 200 from Binance depth endpoint";

    EXPECT_FALSE(response.body.empty())
        << "Response body must not be empty";

    EXPECT_NE(response.body.find("lastUpdateId"), std::string::npos)
        << "Response body must contain 'lastUpdateId'";
    EXPECT_NE(response.body.find("bids"), std::string::npos)
        << "Response body must contain 'bids'";
    EXPECT_NE(response.body.find("asks"), std::string::npos)
        << "Response body must contain 'asks'";
    EXPECT_EQ(response.body.front(), '{')
        << "Response body must be a JSON object starting with '{'";
}

TEST(HttpRestClient, LiveGetBinanceTimeReturnsValidJson)
{
    // A lightweight endpoint to verify the stack works independently of
    // chunked encoding (Binance /time uses Content-Length, not chunked).
    HttpRestClient client;
    const HttpResponse response = client.get("api.binance.com", "/api/v3/time");

    if (response.statusCode == -1)
        GTEST_SKIP() << "No internet connectivity";

    ASSERT_EQ(response.statusCode, 200);
    EXPECT_NE(response.body.find("serverTime"), std::string::npos)
        << "Response body must contain 'serverTime'";
}
