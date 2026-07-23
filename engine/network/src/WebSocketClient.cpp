#include "network/inc/WebSocketClient.hpp"

// OpenSSL is used here only for:
//   EVP_Digest / EVP_sha1 — to compute the Sec-WebSocket-Accept hash
//   RAND_bytes             — to generate frame masking keys
// Neither leaks into the header.
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>   // SHA_DIGEST_LENGTH constant

#include <cstdio>
#include <cstring>

namespace arbitrage::network {

// ---------------------------------------------------------------------------
// File-local constants and helpers
// ---------------------------------------------------------------------------

namespace {

// RFC 6455 §5.2 opcodes
constexpr uint8_t kOpcodeContinuation = 0x00u;
constexpr uint8_t kOpcodeText         = 0x01u;
constexpr uint8_t kOpcodeBinary       = 0x02u;
constexpr uint8_t kOpcodeClose        = 0x08u;
constexpr uint8_t kOpcodePing         = 0x09u;
constexpr uint8_t kOpcodePong         = 0x0Au;

// Frame header bit masks
constexpr uint8_t kFinBit  = 0x80u;
constexpr uint8_t kMaskBit = 0x80u;

// Magic GUID for Sec-WebSocket-Accept computation (RFC 6455 §1.3)
constexpr char kWebSocketGuid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

// Base64 encoding table (RFC 4648)
constexpr char kBase64Table[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

// Encodes `inputLength` bytes from `input` into `output` (null-terminated).
// `output` must be at least ceil(inputLength/3)*4 + 1 bytes.
void base64Encode(const uint8_t* input,
                  std::size_t    inputLength,
                  char*          output) noexcept
{
    std::size_t outputIndex = 0u;
    for (std::size_t inputIndex = 0u; inputIndex < inputLength; inputIndex += 3u)
    {
        const uint32_t b0 = input[inputIndex];
        const uint32_t b1 = (inputIndex + 1u < inputLength)
                            ? input[inputIndex + 1u] : 0u;
        const uint32_t b2 = (inputIndex + 2u < inputLength)
                            ? input[inputIndex + 2u] : 0u;

        output[outputIndex++] = kBase64Table[(b0 >> 2u) & 0x3Fu];
        output[outputIndex++] = kBase64Table[((b0 << 4u) | (b1 >> 4u)) & 0x3Fu];
        output[outputIndex++] = (inputIndex + 1u < inputLength)
            ? kBase64Table[((b1 << 2u) | (b2 >> 6u)) & 0x3Fu] : '=';
        output[outputIndex++] = (inputIndex + 2u < inputLength)
            ? kBase64Table[b2 & 0x3Fu] : '=';
    }
    output[outputIndex] = '\0';
}

}  // namespace

// ---------------------------------------------------------------------------
// webSocketResultToString
// ---------------------------------------------------------------------------

const char* webSocketResultToString(WebSocketResult result) noexcept
{
    switch (result)
    {
        case WebSocketResult::Success:          return "Success";
        case WebSocketResult::NotConnected:     return "NotConnected";
        case WebSocketResult::HandshakeFailed:  return "HandshakeFailed";
        case WebSocketResult::FrameError:       return "FrameError";
        case WebSocketResult::BufferTooSmall:   return "BufferTooSmall";
        case WebSocketResult::ConnectionClosed: return "ConnectionClosed";
    }
    return "UnknownWebSocketResult";
}

// ---------------------------------------------------------------------------
// detail::buildMaskedFrame
// ---------------------------------------------------------------------------

namespace detail {

std::size_t buildMaskedFrame(
    uint8_t        opcode,
    bool           finBit,
    const uint8_t* payload,
    std::size_t    payloadSize,
    const uint8_t  maskKey[4],
    uint8_t*       outputBuffer,
    std::size_t    outputCapacity) noexcept
{
    // Compute how many bytes the frame header needs (2 base + 0/2/8 extended).
    const std::size_t extendedLengthBytes = (payloadSize <= 125u)   ? 0u
                                          : (payloadSize <= 65535u) ? 2u : 8u;
    const std::size_t headerSize  = 2u + extendedLengthBytes;
    const std::size_t requiredSize = headerSize + 4u + payloadSize;  // +4 = mask key

    if (requiredSize > outputCapacity)
        return 0u;

    std::size_t index = 0u;

    // Byte 0: FIN bit + opcode.
    outputBuffer[index++] = (finBit ? kFinBit : 0x00u) | (opcode & 0x0Fu);

    // Byte 1 (+ extended length): MASK bit + payload length.
    if (payloadSize <= 125u)
    {
        outputBuffer[index++] = kMaskBit | static_cast<uint8_t>(payloadSize);
    }
    else if (payloadSize <= 65535u)
    {
        outputBuffer[index++] = kMaskBit | 126u;
        outputBuffer[index++] = static_cast<uint8_t>((payloadSize >> 8u) & 0xFFu);
        outputBuffer[index++] = static_cast<uint8_t>( payloadSize        & 0xFFu);
    }
    else
    {
        outputBuffer[index++] = kMaskBit | 127u;
        for (int shift = 56; shift >= 0; shift -= 8)
            outputBuffer[index++] =
                static_cast<uint8_t>((payloadSize >> static_cast<unsigned>(shift)) & 0xFFu);
    }

    // Masking key (4 bytes).
    outputBuffer[index++] = maskKey[0];
    outputBuffer[index++] = maskKey[1];
    outputBuffer[index++] = maskKey[2];
    outputBuffer[index++] = maskKey[3];

    // Masked payload.
    for (std::size_t payloadIndex = 0u; payloadIndex < payloadSize; ++payloadIndex)
        outputBuffer[index++] = payload[payloadIndex] ^ maskKey[payloadIndex % 4u];

    return index;
}

}  // namespace detail

// ---------------------------------------------------------------------------
// WebSocketClient private helpers
// ---------------------------------------------------------------------------

bool WebSocketClient::readExact(uint8_t* buffer, std::size_t count) noexcept
{
    std::size_t totalRead = 0u;
    while (totalRead < count)
    {
        const int bytesRead = tlsConnection_->receiveBytes(
            buffer + totalRead, count - totalRead);
        if (bytesRead <= 0)
        {
            isConnected_ = false;
            return false;
        }
        totalRead += static_cast<std::size_t>(bytesRead);
    }
    return true;
}

WebSocketResult WebSocketClient::sendFrame(
    uint8_t        opcode,
    const uint8_t* payload,
    std::size_t    payloadSize) noexcept
{
    if (!isConnected_)
        return WebSocketResult::NotConnected;

    if (payloadSize > kMaxOutgoingPayloadSize)
        return WebSocketResult::FrameError;

    // Header (10 max) + mask key (4) + payload
    uint8_t frameBuffer[kMaxOutgoingPayloadSize + 14u];

    // Generate a cryptographically random 4-byte masking key (required by RFC 6455).
    uint8_t maskKey[4];
    RAND_bytes(maskKey, 4);

    const std::size_t frameSize = detail::buildMaskedFrame(
        opcode, true /* FIN */,
        payload, payloadSize,
        maskKey, frameBuffer, sizeof(frameBuffer));

    if (frameSize == 0u)
        return WebSocketResult::FrameError;

    const TlsResult sendResult =
        tlsConnection_->sendBytes(frameBuffer, frameSize);
    return (sendResult == TlsResult::Success)
        ? WebSocketResult::Success
        : WebSocketResult::FrameError;
}

// ---------------------------------------------------------------------------
// connect — HTTP/1.1 Upgrade handshake
// ---------------------------------------------------------------------------

WebSocketResult WebSocketClient::connect(
    TlsConnection&   tlsConnection,
    std::string_view hostname,
    std::string_view path) noexcept
{
    tlsConnection_ = &tlsConnection;
    isConnected_   = false;
    assemblyBufferUsed_ = 0u;
    isAssembling_       = false;

    if (!tlsConnection_->isConnected())
        return WebSocketResult::NotConnected;

    // -----------------------------------------------------------------------
    // 1. Generate 16 random bytes as the WebSocket key and base64-encode them.
    //    The key is used to verify the server's Sec-WebSocket-Accept response.
    // -----------------------------------------------------------------------
    uint8_t keyBytes[16];
    RAND_bytes(keyBytes, 16);

    char base64Key[25];  // base64(16 bytes) = 24 chars + null terminator
    base64Encode(keyBytes, 16u, base64Key);

    // -----------------------------------------------------------------------
    // 2. Build and send the HTTP upgrade request.
    // -----------------------------------------------------------------------
    char requestBuffer[512];
    const int requestLength = std::snprintf(
        requestBuffer, sizeof(requestBuffer),
        "GET %.*s HTTP/1.1\r\n"
        "Host: %.*s\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: %s\r\n"
        "Sec-WebSocket-Version: 13\r\n"
        "\r\n",
        static_cast<int>(path.size()),     path.data(),
        static_cast<int>(hostname.size()), hostname.data(),
        base64Key);

    if (requestLength <= 0 ||
        static_cast<std::size_t>(requestLength) >= sizeof(requestBuffer))
        return WebSocketResult::HandshakeFailed;

    if (tlsConnection_->sendBytes(
            reinterpret_cast<const uint8_t*>(requestBuffer),
            static_cast<std::size_t>(requestLength)) != TlsResult::Success)
        return WebSocketResult::HandshakeFailed;

    // -----------------------------------------------------------------------
    // 3. Read the HTTP response byte-by-byte until the end of headers (\r\n\r\n).
    //    Cold path: called once at startup, byte-by-byte reading is acceptable.
    // -----------------------------------------------------------------------
    static constexpr std::size_t kResponseBufferSize = 2048u;
    char     responseBuffer[kResponseBufferSize];
    std::size_t responseLength = 0u;

    while (responseLength < kResponseBufferSize - 1u)
    {
        if (tlsConnection_->receiveBytes(
                reinterpret_cast<uint8_t*>(responseBuffer + responseLength), 1u) <= 0)
            return WebSocketResult::HandshakeFailed;

        ++responseLength;

        if (responseLength >= 4u &&
            responseBuffer[responseLength - 4u] == '\r' &&
            responseBuffer[responseLength - 3u] == '\n' &&
            responseBuffer[responseLength - 2u] == '\r' &&
            responseBuffer[responseLength - 1u] == '\n')
            break;
    }
    responseBuffer[responseLength] = '\0';

    // -----------------------------------------------------------------------
    // 4. Verify HTTP 101 Switching Protocols.
    // -----------------------------------------------------------------------
    if (std::strncmp(responseBuffer, "HTTP/1.1 101", 12) != 0)
        return WebSocketResult::HandshakeFailed;

    // -----------------------------------------------------------------------
    // 5. Verify Sec-WebSocket-Accept.
    //    Expected = base64(SHA1(base64Key + kWebSocketGuid))
    //    Uses EVP_Digest to avoid the deprecated SHA1() function in OpenSSL 3.x.
    // -----------------------------------------------------------------------
    // Build the key+GUID string on the stack — avoids a heap allocation on the
    // cold startup path (60 chars > GCC's SSO limit of ~15).
    // base64Key = 24 chars, kWebSocketGuid = 36 chars, combined = 60 chars + null.
    char keyPlusGuid[64];
    const int keyPlusGuidLength = std::snprintf(
        keyPlusGuid, sizeof(keyPlusGuid), "%s%s", base64Key, kWebSocketGuid);
    if (keyPlusGuidLength <= 0 ||
        static_cast<std::size_t>(keyPlusGuidLength) >= sizeof(keyPlusGuid))
        return WebSocketResult::HandshakeFailed;

    uint8_t      sha1Hash[SHA_DIGEST_LENGTH];
    unsigned int hashLength = SHA_DIGEST_LENGTH;
    EVP_Digest(keyPlusGuid, static_cast<std::size_t>(keyPlusGuidLength),
               sha1Hash, &hashLength, EVP_sha1(), nullptr);

    char expectedAccept[29];  // base64(20 bytes) = 28 chars + null terminator
    base64Encode(sha1Hash, SHA_DIGEST_LENGTH, expectedAccept);

    const char* acceptHeader = std::strstr(responseBuffer, "Sec-WebSocket-Accept: ");
    if (acceptHeader == nullptr)
        return WebSocketResult::HandshakeFailed;

    acceptHeader += std::strlen("Sec-WebSocket-Accept: ");

    // Bounds check: guard against a malformed response where the header value
    // would extend past the end of the buffer.
    if (acceptHeader >= responseBuffer + responseLength)
        return WebSocketResult::HandshakeFailed;

    if (std::strncmp(acceptHeader, expectedAccept, std::strlen(expectedAccept)) != 0)
        return WebSocketResult::HandshakeFailed;

    isConnected_ = true;
    return WebSocketResult::Success;
}

// ---------------------------------------------------------------------------
// sendTextFrame
// ---------------------------------------------------------------------------

WebSocketResult WebSocketClient::sendTextFrame(std::string_view payload) noexcept
{
    return sendFrame(kOpcodeText,
                     reinterpret_cast<const uint8_t*>(payload.data()),
                     payload.size());
}

// ---------------------------------------------------------------------------
// readNextTextFrame — inner loop: handles control frames transparently
// ---------------------------------------------------------------------------

int WebSocketClient::readNextTextFrame(uint8_t*    destinationBuffer,
                                        std::size_t bufferCapacity) noexcept
{
    if (!isConnected_)
        return -1;

    while (true)
    {
        // -------------------------------------------------------------------
        // Read the 2-byte frame header.
        // -------------------------------------------------------------------
        uint8_t header[2];
        if (!readExact(header, 2u))
            return -1;

        const bool    finBit   = (header[0] & 0x80u) != 0u;
        const uint8_t opcode   = header[0] & 0x0Fu;
        const bool    isMasked = (header[1] & 0x80u) != 0u;
        const uint8_t len7     = header[1] & 0x7Fu;

        // -------------------------------------------------------------------
        // Extended payload length (RFC 6455 §5.2).
        // -------------------------------------------------------------------
        std::size_t payloadSize = len7;
        if (len7 == 126u)
        {
            uint8_t extLen[2];
            if (!readExact(extLen, 2u))
                return -1;
            payloadSize = (static_cast<std::size_t>(extLen[0]) << 8u)
                        |  static_cast<std::size_t>(extLen[1]);
        }
        else if (len7 == 127u)
        {
            uint8_t extLen[8];
            if (!readExact(extLen, 8u))
                return -1;
            payloadSize = 0u;
            for (int byteIndex = 0; byteIndex < 8; ++byteIndex)
                payloadSize = (payloadSize << 8u)
                            | static_cast<std::size_t>(extLen[byteIndex]);
        }

        // -------------------------------------------------------------------
        // Masking key (server-to-client frames must NOT be masked per RFC 6455,
        // but we handle it defensively).
        // -------------------------------------------------------------------
        uint8_t maskKey[4] = { 0, 0, 0, 0 };
        if (isMasked)
        {
            if (!readExact(maskKey, 4u))
                return -1;
        }

        // -------------------------------------------------------------------
        // Control frames (PING, PONG, CLOSE) — payload ≤ 125 bytes.
        // -------------------------------------------------------------------
        const bool isControlFrame = (opcode & 0x08u) != 0u;

        if (isControlFrame)
        {
            if (payloadSize > 125u)
                return -1;  // RFC 6455 §5.5: control frames must not exceed 125 bytes

            uint8_t controlPayload[125];
            if (payloadSize > 0u && !readExact(controlPayload, payloadSize))
                return -1;

            if (isMasked)
            {
                for (std::size_t byteIndex = 0u; byteIndex < payloadSize; ++byteIndex)
                    controlPayload[byteIndex] ^= maskKey[byteIndex % 4u];
            }

            if (opcode == kOpcodePing)
            {
                // RFC 6455 §5.5.3: PONG must echo the exact payload of the PING.
                static_cast<void>(sendFrame(kOpcodePong, controlPayload, payloadSize));
                continue;
            }
            if (opcode == kOpcodeClose)
            {
                static_cast<void>(sendFrame(kOpcodeClose, nullptr, 0u));
                isConnected_ = false;
                return 0;
            }
            // PONG or unknown control frame: ignore and continue reading.
            continue;
        }

        // -------------------------------------------------------------------
        // Data frames (text, binary, continuation).
        // -------------------------------------------------------------------
        const bool isDataStart   = (opcode == kOpcodeText || opcode == kOpcodeBinary);
        const bool isContinuation = (opcode == kOpcodeContinuation);

        if (!isDataStart && !isContinuation)
            return -1;  // unknown opcode

        if (isContinuation && !isAssembling_)
            return -1;  // protocol error: continuation without a preceding data frame

        if (isDataStart)
        {
            // New message — reset assembly state.
            assemblyBufferUsed_ = 0u;
            isAssembling_       = !finBit;  // true only if this is the first fragment

            if (finBit)
            {
                // Non-fragmented message: read directly into the caller's buffer.
                if (payloadSize > bufferCapacity)
                    return -1;

                if (payloadSize > 0u && !readExact(destinationBuffer, payloadSize))
                    return -1;

                if (isMasked)
                {
                    for (std::size_t byteIndex = 0u; byteIndex < payloadSize; ++byteIndex)
                        destinationBuffer[byteIndex] ^= maskKey[byteIndex % 4u];
                }
                return static_cast<int>(payloadSize);
            }
            // else: first fragment of a multi-frame message — fall through to assembly
        }

        // Fragmented path: accumulate this fragment into the assembly buffer.
        if (assemblyBufferUsed_ + payloadSize > kMaxAssemblyBufferSize)
            return -1;  // assembled message too large

        if (payloadSize > 0u &&
            !readExact(assemblyBuffer_ + assemblyBufferUsed_, payloadSize))
            return -1;

        if (isMasked)
        {
            for (std::size_t byteIndex = 0u; byteIndex < payloadSize; ++byteIndex)
                assemblyBuffer_[assemblyBufferUsed_ + byteIndex] ^=
                    maskKey[byteIndex % 4u];
        }
        assemblyBufferUsed_ += payloadSize;

        if (finBit)
        {
            // Final fragment: deliver the fully assembled message to the caller.
            if (assemblyBufferUsed_ > bufferCapacity)
                return -1;

            std::memcpy(destinationBuffer, assemblyBuffer_, assemblyBufferUsed_);
            const int totalSize = static_cast<int>(assemblyBufferUsed_);
            assemblyBufferUsed_ = 0u;
            isAssembling_       = false;
            return totalSize;
        }
        // else: more fragments expected — loop back to read the next frame
    }
}

// ---------------------------------------------------------------------------
// close
// ---------------------------------------------------------------------------

void WebSocketClient::close() noexcept
{
    if (isConnected_)
    {
        // Best-effort close frame: if the send fails (e.g. connection already
        // broken), the result is intentionally discarded — we're shutting down.
        static_cast<void>(sendFrame(kOpcodeClose, nullptr, 0u));
        isConnected_ = false;
    }
    tlsConnection_      = nullptr;
    assemblyBufferUsed_ = 0u;
    isAssembling_       = false;
}

// ---------------------------------------------------------------------------
// isConnected
// ---------------------------------------------------------------------------

bool WebSocketClient::isConnected() const noexcept
{
    // Also check the underlying TLS layer: if the caller closed the TlsConnection
    // directly (without going through WebSocketClient::close()), the two states
    // would otherwise silently desync.
    return isConnected_
        && tlsConnection_ != nullptr
        && tlsConnection_->isConnected();
}

}  // namespace arbitrage::network
