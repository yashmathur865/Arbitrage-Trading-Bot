#pragma once

// WebSocketClient.hpp — RFC 6455 WebSocket client built on top of TlsConnection.
//
// Abstraction contract:
//   Nothing above this layer ever constructs a raw WebSocket frame or handles
//   HTTP upgrade details.  Callers only see connect/send/receive/close.
//
// Protocol handled internally (invisible to callers):
//   • HTTP/1.1 Upgrade handshake (Sec-WebSocket-Key, Accept verification)
//   • Frame encoding: client→server frames are always masked (RFC 6455 §5.3)
//   • Frame decoding: FIN fragments reassembled transparently
//   • PING → automatic PONG reply echoing exact payload (RFC 6455 §5.5.3)
//   • PONG → silently ignored
//   • CLOSE → close frame echoed, connection marked disconnected
//
// detail::buildMaskedFrame is exposed for offline unit testing of the pure
// framing logic.  It has no I/O side effects.

#include "network/inc/TlsConnection.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace arbitrage::network {

// ---------------------------------------------------------------------------
enum class WebSocketResult : uint8_t
{
    Success,
    NotConnected,       // method called before connect(), or after disconnect
    HandshakeFailed,    // HTTP 101 upgrade rejected or Accept header mismatch
    FrameError,         // malformed frame, protocol violation, or buffer overflow
    BufferTooSmall,     // caller's destination buffer cannot hold the message
    ConnectionClosed,   // remote sent a WebSocket CLOSE frame
};

[[nodiscard]] const char* webSocketResultToString(WebSocketResult result) noexcept;

// ---------------------------------------------------------------------------
// detail — pure framing helpers, exposed for unit testing.
// ---------------------------------------------------------------------------
namespace detail {

// Build a masked WebSocket frame into outputBuffer.
// maskKey must point to exactly 4 bytes.
// Returns the number of bytes written, or 0 if outputBuffer is too small.
[[nodiscard]] std::size_t buildMaskedFrame(
    uint8_t        opcode,
    bool           isFinalFragment,
    const uint8_t* payload,
    std::size_t    payloadSize,
    const uint8_t  maskingKey[4],
    uint8_t*       outputBuffer,
    std::size_t    outputCapacity) noexcept;

}  // namespace detail

// ---------------------------------------------------------------------------
class WebSocketClient
{
    // Maximum size of a reassembled fragmented message.
    // Binance combined-stream depth updates are typically < 4 KB.
    static constexpr std::size_t kMaxAssemblyBufferSize = 16'384u;

    // Maximum payload we will build into a single outgoing frame.
    // Subscribe messages are < 200 bytes; close / pong are < 125 bytes.
    static constexpr std::size_t kMaxOutgoingPayloadSize = 1024u;

    TlsConnection* tlsConnection_{ nullptr };
    bool           isConnected_{ false };

    // Assembly state for fragmented messages (FIN=0 frames).
    uint8_t     assemblyBuffer_[kMaxAssemblyBufferSize]{};
    std::size_t assemblyBufferUsed_{ 0u };
    bool        isAssembling_{ false };

    // Read exactly byteCount bytes from the TLS layer, looping as needed.
    [[nodiscard]] bool readExact(uint8_t* buffer, std::size_t byteCount) noexcept;

    // Build and send one masked WebSocket frame (opcode, FIN=1, payload).
    [[nodiscard]] WebSocketResult sendFrame(uint8_t        opcode,
                                             const uint8_t* payload,
                                             std::size_t    payloadSize) noexcept;

public:
    WebSocketClient() = default;

    WebSocketClient(const WebSocketClient&)            = delete;
    WebSocketClient& operator=(const WebSocketClient&) = delete;
    WebSocketClient(WebSocketClient&&)                 = delete;
    WebSocketClient& operator=(WebSocketClient&&)      = delete;

    // -----------------------------------------------------------------------
    // connect — performs the HTTP/1.1 Upgrade handshake over an already-
    // connected TlsConnection.  On success the caller can immediately begin
    // sending/receiving WebSocket frames.
    //
    // hostname  : used in the Host header (e.g. "stream.binance.com:9443")
    // path      : full path + query string (e.g. "/stream?streams=btcusdt@depth@100ms")
    // -----------------------------------------------------------------------
    [[nodiscard]] WebSocketResult connect(TlsConnection&   tlsConnection,
                                          std::string_view hostname,
                                          std::string_view path) noexcept;

    // -----------------------------------------------------------------------
    // sendTextFrame — encodes payload as a masked RFC 6455 text frame and
    // transmits it.  Used to send SUBSCRIBE / UNSUBSCRIBE messages.
    // -----------------------------------------------------------------------
    [[nodiscard]] WebSocketResult sendTextFrame(std::string_view payload) noexcept;

    // -----------------------------------------------------------------------
    // readNextTextFrame — reads the next complete text or binary message into
    // destinationBuffer.  Handles control frames (PING/PONG/CLOSE) internally
    // without surfacing them to the caller.  Reassembles fragmented messages.
    //
    // Returns:  > 0   bytes written to destinationBuffer (the message)
    //           = 0   remote sent a CLOSE frame (connection now closed)
    //           < 0   error; call isConnected() — false means fatal disconnect
    // -----------------------------------------------------------------------
    [[nodiscard]] int readNextTextFrame(uint8_t*    destinationBuffer,
                                        std::size_t bufferCapacity) noexcept;

    // -----------------------------------------------------------------------
    // close — sends a WebSocket CLOSE frame if still connected and resets
    // internal state.  Does NOT close the underlying TlsConnection — the
    // caller controls the TlsConnection lifetime.
    // -----------------------------------------------------------------------
    void close() noexcept;

    [[nodiscard]] bool isConnected() const noexcept;
};

}  // namespace arbitrage::network
