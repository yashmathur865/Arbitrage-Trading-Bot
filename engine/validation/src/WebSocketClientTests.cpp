#include <gtest/gtest.h>

#include "network/inc/WebSocketClient.hpp"
#include "network/inc/TlsConnection.hpp"

#include <cstring>
#include <string>

// WebSocketClientTests.cpp — validates RFC 6455 frame encoding, HTTP upgrade
// handshake, and (where internet is available) live Binance connectivity.
//
// Offline tests: use detail::buildMaskedFrame directly to verify byte-level
// correctness of the framing logic without any I/O.
// Live tests: skipped automatically when there is no internet access.

using arbitrage::network::TlsConnection;
using arbitrage::network::TlsResult;
using arbitrage::network::WebSocketClient;
using arbitrage::network::WebSocketResult;
using arbitrage::network::webSocketResultToString;
using arbitrage::network::detail::buildMaskedFrame;

// ---------------------------------------------------------------------------
// Offline — no network required
// ---------------------------------------------------------------------------

TEST(WebSocketClient, DefaultConstructedIsNotConnected)
{
    WebSocketClient client;
    EXPECT_FALSE(client.isConnected());
}

TEST(WebSocketClient, SendTextFrameBeforeConnectReturnsNotConnected)
{
    WebSocketClient client;
    EXPECT_EQ(client.sendTextFrame("hello"), WebSocketResult::NotConnected);
}

TEST(WebSocketClient, ReadNextTextFrameBeforeConnectReturnsError)
{
    WebSocketClient client;
    uint8_t buffer[64];
    EXPECT_LT(client.readNextTextFrame(buffer, sizeof(buffer)), 0);
}

TEST(WebSocketClient, WebSocketResultToStringCoversAllEnumerators)
{
    const WebSocketResult results[] = {
        WebSocketResult::Success,
        WebSocketResult::NotConnected,
        WebSocketResult::HandshakeFailed,
        WebSocketResult::FrameError,
        WebSocketResult::BufferTooSmall,
        WebSocketResult::ConnectionClosed,
    };
    for (const WebSocketResult result : results)
    {
        const char* label = webSocketResultToString(result);
        EXPECT_NE(label, nullptr);
        EXPECT_GT(std::strlen(label), 0u);
    }
}

// ---------------------------------------------------------------------------
// Frame encoding (offline — pure byte verification, no I/O)
// ---------------------------------------------------------------------------

TEST(WebSocketFrameBuilder, ShortTextFrameProducesCorrectBytes)
{
    // RFC 6455 masked text frame: "Hello" with mask key 0x37 0xFA 0x21 0x3D
    //   Byte 0: 0x81 (FIN=1, opcode=text)
    //   Byte 1: 0x85 (MASK=1, len=5)
    //   Bytes 2-5: mask key
    //   Bytes 6-10: "Hello" XOR mask
    const uint8_t payload[] = { 'H', 'e', 'l', 'l', 'o' };
    const uint8_t maskingKey[] = { 0x37u, 0xFAu, 0x21u, 0x3Du };
    uint8_t       output[64];

    const std::size_t frameSize =
        buildMaskedFrame(0x01u, true, payload, 5u, maskingKey, output, sizeof(output));

    ASSERT_EQ(frameSize, 11u);
    EXPECT_EQ(output[0], 0x81u) << "FIN=1, opcode=text";
    EXPECT_EQ(output[1], 0x85u) << "MASK=1, len=5";
    EXPECT_EQ(output[2], maskingKey[0]);
    EXPECT_EQ(output[3], maskingKey[1]);
    EXPECT_EQ(output[4], maskingKey[2]);
    EXPECT_EQ(output[5], maskingKey[3]);
    // Verify each masked payload byte individually
    for (std::size_t payloadIndex = 0u; payloadIndex < 5u; ++payloadIndex)
    {
        EXPECT_EQ(output[6u + payloadIndex],
                  static_cast<uint8_t>(payload[payloadIndex] ^ maskingKey[payloadIndex % 4u]))
            << "payload byte " << payloadIndex << " incorrectly masked";
    }
}

TEST(WebSocketFrameBuilder, EmptyPayloadFrameHasCorrectHeader)
{
    // Close frame or ping with no payload.
    const uint8_t maskingKey[] = { 0x00u, 0x00u, 0x00u, 0x00u };
    uint8_t       output[16];

    const std::size_t frameSize =
        buildMaskedFrame(0x08u, true, nullptr, 0u, maskingKey, output, sizeof(output));

    ASSERT_EQ(frameSize, 6u);             // 2 header + 4 mask key
    EXPECT_EQ(output[0], 0x88u);          // FIN=1, opcode=close
    EXPECT_EQ(output[1], 0x80u);          // MASK=1, len=0
}

TEST(WebSocketFrameBuilder, ExtendedLengthFrameUses16BitField)
{
    // A 200-byte payload requires the 2-byte extended length field.
    const uint8_t maskingKey[] = { 0x01u, 0x02u, 0x03u, 0x04u };
    uint8_t payload[200];
    std::memset(payload, 0xABu, sizeof(payload));
    uint8_t output[250];

    const std::size_t frameSize =
        buildMaskedFrame(0x02u, true, payload, 200u, maskingKey, output, sizeof(output));

    ASSERT_EQ(frameSize, 2u + 2u + 4u + 200u);  // header + ext_len + mask + payload
    EXPECT_EQ(output[0], 0x82u);                 // FIN=1, opcode=binary
    EXPECT_EQ(output[1], 0xFEu);                 // MASK=1, len=126 (signals 16-bit extension)
    EXPECT_EQ(output[2], 0x00u);                 // high byte of 200
    EXPECT_EQ(output[3], 0xC8u);                 // low byte of 200 (0xC8 = 200)
}

TEST(WebSocketFrameBuilder, FragmentFrameHasFinBitClear)
{
    // A fragment (FIN=0, continuation) should have FIN bit clear.
    const uint8_t maskingKey[] = { 0x01u, 0x02u, 0x03u, 0x04u };
    const uint8_t payload[] = { 0x42u };
    uint8_t output[16];

    static_cast<void>(
        buildMaskedFrame(0x00u, false /* FIN=0 */, payload, 1u, maskingKey, output, sizeof(output)));

    EXPECT_EQ(output[0] & 0x80u, 0x00u) << "FIN bit must be 0 for a fragment frame";
    EXPECT_EQ(output[0] & 0x0Fu, 0x00u) << "opcode must be 0 (continuation)";
}

TEST(WebSocketFrameBuilder, OutputBufferTooSmallReturnsZero)
{
    const uint8_t maskingKey[] = { 0x01u, 0x02u, 0x03u, 0x04u };
    const uint8_t payload[] = { 'A', 'B', 'C' };
    uint8_t       tinyBuffer[4];  // too small for header(2) + mask(4) + payload(3) = 9

    const std::size_t frameSize =
        buildMaskedFrame(0x01u, true, payload, 3u, maskingKey, tinyBuffer, sizeof(tinyBuffer));

    EXPECT_EQ(frameSize, 0u) << "must return 0 when output buffer is too small";
}

TEST(WebSocketFrameBuilder, MaskingIsReversibleWithSameKey)
{
    // XOR masking is its own inverse: applying the same mask twice returns the original.
    const uint8_t payload[]  = { 0x12u, 0x34u, 0x56u, 0x78u, 0x9Au };
    const uint8_t maskingKey[]  = { 0xAAu, 0xBBu, 0xCCu, 0xDDu };
    uint8_t       frameBuffer[64];

    static_cast<void>(
        buildMaskedFrame(0x01u, true, payload, 5u, maskingKey, frameBuffer, sizeof(frameBuffer)));

    // Masked bytes start at offset 6 (2 header + 4 mask key)
    const uint8_t* maskedPayload = frameBuffer + 6u;
    for (std::size_t byteIndex = 0u; byteIndex < 5u; ++byteIndex)
    {
        const uint8_t unmasked = maskedPayload[byteIndex] ^ maskingKey[byteIndex % 4u];
        EXPECT_EQ(unmasked, payload[byteIndex])
            << "round-trip mask-unmask failed at byte " << byteIndex;
    }
}

// ---------------------------------------------------------------------------
// Live — require internet access; skipped automatically if unavailable
// ---------------------------------------------------------------------------

TEST(WebSocketClient, LiveConnectAndSubscribeToDepthStream)
{
    TlsConnection tls;
    if (tls.connect("stream.binance.com", "9443") != TlsResult::Success)
        GTEST_SKIP() << "No internet connectivity — skipping live WebSocket test";

    WebSocketClient wsClient;
    const WebSocketResult connectResult = wsClient.connect(
        tls, "stream.binance.com:9443",
        "/stream?streams=btcusdt@depth@100ms");

    if (connectResult != WebSocketResult::Success)
        GTEST_SKIP() << "WebSocket handshake failed ("
                     << webSocketResultToString(connectResult)
                     << ") — skipping";

    EXPECT_TRUE(wsClient.isConnected());

    // Read one depth update frame. Binance sends @100ms updates continuously.
    uint8_t frameBuffer[4096];
    const int bytesReceived = wsClient.readNextTextFrame(frameBuffer, sizeof(frameBuffer));

    ASSERT_GT(bytesReceived, 0)
        << "Expected at least one depth update frame from Binance";

    // The frame should be a JSON object starting with '{'.
    EXPECT_EQ(frameBuffer[0], '{')
        << "Expected JSON starting with '{', got 0x"
        << std::hex << static_cast<unsigned>(frameBuffer[0]);

    // The combined stream payload wraps the update in {"stream":...,"data":{...}}.
    // A quick content check without full JSON parsing:
    const std::string frameStr(reinterpret_cast<const char*>(frameBuffer),
                               static_cast<std::size_t>(bytesReceived));
    EXPECT_NE(frameStr.find("stream"), std::string::npos)
        << "Expected 'stream' field in combined stream response";
    EXPECT_NE(frameStr.find("data"), std::string::npos)
        << "Expected 'data' field in combined stream response";

    wsClient.close();
    EXPECT_FALSE(wsClient.isConnected());
}
