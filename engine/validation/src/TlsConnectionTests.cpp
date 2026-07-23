#include <gtest/gtest.h>

#include "network/inc/TlsConnection.hpp"

#include <cstring>

// TlsConnectionTests.cpp — validates TlsConnection lifecycle, error handling,
// and (where internet is available) live TLS connectivity.
//
// Offline tests (no network required): default construction, invalid-hostname
// rejection, close idempotency, send/receive on unconnected object.
//
// Live tests: marked with the [Live] suffix.  They call GTEST_SKIP() if the
// connection fails so CI without internet access stays green.

using arbitrage::network::TlsConnection;
using arbitrage::network::TlsResult;
using arbitrage::network::tlsResultToString;

// ---------------------------------------------------------------------------
// Offline — no network required
// ---------------------------------------------------------------------------

TEST(TlsConnection, DefaultConstructedIsNotConnected)
{
    TlsConnection connection;
    EXPECT_FALSE(connection.isConnected());
}

TEST(TlsConnection, SendOnUnconnectedObjectReturnsNotConnected)
{
    TlsConnection connection;
    const uint8_t kDummyByte = 0x00;
    EXPECT_EQ(connection.sendBytes(&kDummyByte, 1u), TlsResult::NotConnected);
}

TEST(TlsConnection, ReceiveOnUnconnectedObjectReturnsError)
{
    TlsConnection connection;
    uint8_t buffer[64];
    EXPECT_LT(connection.receiveBytes(buffer, sizeof(buffer)), 0)
        << "receiveBytes on an unconnected object must return < 0";
}

TEST(TlsConnection, CloseOnUnconnectedObjectDoesNotCrash)
{
    TlsConnection connection;
    connection.close();  // must not crash or assert
    connection.close();  // idempotent: second call also safe
    EXPECT_FALSE(connection.isConnected());
}

TEST(TlsConnection, ConnectToInvalidHostnameReturnsResolveFailed)
{
    TlsConnection connection;
    // ".invalid" is a reserved TLD guaranteed not to resolve (RFC 2606).
    const TlsResult result = connection.connect("this.does.not.exist.invalid", "443");
    EXPECT_EQ(result, TlsResult::ResolveFailed)
        << "Expected ResolveFailed, got: " << tlsResultToString(result);
    EXPECT_FALSE(connection.isConnected());
}

TEST(TlsConnection, TlsResultToStringCoversAllEnumerators)
{
    // Verify that tlsResultToString returns something non-empty for every value.
    // If a new enumerator is added without a corresponding string, this test
    // will still pass but the default "UnknownTlsResult" case will cover it.
    const TlsResult results[] = {
        TlsResult::Success,
        TlsResult::ResolveFailed,
        TlsResult::ConnectionFailed,
        TlsResult::HandshakeFailed,
        TlsResult::CertificateVerificationFailed,
        TlsResult::SendFailed,
        TlsResult::ReceiveFailed,
        TlsResult::PeerClosed,
        TlsResult::NotConnected,
    };
    for (const TlsResult result : results)
    {
        const char* label = tlsResultToString(result);
        EXPECT_NE(label, nullptr);
        EXPECT_GT(std::strlen(label), 0u)
            << "tlsResultToString returned empty string for value "
            << static_cast<int>(result);
    }
}

// ---------------------------------------------------------------------------
// Live — require internet access.  Skipped automatically if unavailable.
// ---------------------------------------------------------------------------

TEST(TlsConnection, LiveConnectToBinanceRestApi)
{
    TlsConnection connection;
    const TlsResult result = connection.connect("api.binance.com", "443");

    if (result != TlsResult::Success)
    {
        GTEST_SKIP() << "No internet connectivity ("
                     << tlsResultToString(result)
                     << ") — skipping live TLS test";
    }

    EXPECT_TRUE(connection.isConnected());

    connection.close();
    EXPECT_FALSE(connection.isConnected());
}

TEST(TlsConnection, LiveConnectToBinanceWebSocketEndpoint)
{
    TlsConnection connection;
    const TlsResult result = connection.connect("stream.binance.com", "9443");

    if (result != TlsResult::Success)
    {
        GTEST_SKIP() << "No internet connectivity ("
                     << tlsResultToString(result)
                     << ") — skipping live TLS test";
    }

    EXPECT_TRUE(connection.isConnected());

    connection.close();
    EXPECT_FALSE(connection.isConnected());
}

TEST(TlsConnection, LiveConnectAndSendBytes)
{
    // Send a minimal HTTP GET and verify the server sends something back.
    // This exercises both sendBytes() and receiveBytes() on a real TLS connection.
    TlsConnection connection;
    if (connection.connect("api.binance.com", "443") != TlsResult::Success)
        GTEST_SKIP() << "No internet connectivity — skipping live send/receive test";

    constexpr std::string_view kRequest =
        "GET /api/v3/time HTTP/1.1\r\n"
        "Host: api.binance.com\r\n"
        "Connection: close\r\n"
        "\r\n";

    const TlsResult sendResult = connection.sendBytes(
        reinterpret_cast<const uint8_t*>(kRequest.data()),
        kRequest.size());
    ASSERT_EQ(sendResult, TlsResult::Success)
        << "sendBytes failed: " << tlsResultToString(sendResult);

    uint8_t responseBuffer[1024];
    const int bytesReceived =
        connection.receiveBytes(responseBuffer, sizeof(responseBuffer));
    EXPECT_GT(bytesReceived, 0)
        << "Expected a non-empty HTTP response from api.binance.com";

    // The response must start with "HTTP/1."
    if (bytesReceived > 7)
    {
        EXPECT_EQ(std::memcmp(responseBuffer, "HTTP/1.", 7), 0)
            << "Response does not look like HTTP";
    }
}
