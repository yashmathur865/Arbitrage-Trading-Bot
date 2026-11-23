#include "network/inc/HttpRestClient.hpp"
#include "network/inc/TlsConnection.hpp"

#include <charconv>   // std::from_chars for hex chunk-size parsing
#include <cctype>     // std::tolower
#include <cstdio>     // std::snprintf
#include <cstdlib>    // std::strtol
#include <cstring>    // std::strlen, std::strncmp

namespace arbitrage::network {

// ---------------------------------------------------------------------------
// File-local I/O and parsing helpers
// ---------------------------------------------------------------------------

namespace {

// Read response headers byte-by-byte until the empty line (\r\n\r\n).
// Null-terminates headerBuffer and returns the number of bytes read,
// or 0 on I/O error or buffer exhaustion.
std::size_t readHeaders(TlsConnection& tlsConnection,
                        char*          headerBuffer,
                        std::size_t    headerBufferCapacity) noexcept
{
    std::size_t bytesRead = 0u;
    while (bytesRead < headerBufferCapacity - 1u)
    {
        if (tlsConnection.receiveBytes(
                reinterpret_cast<uint8_t*>(headerBuffer + bytesRead), 1u) <= 0)
            return 0u;
        ++bytesRead;

        if (bytesRead >= 4u &&
            headerBuffer[bytesRead - 4u] == '\r' &&
            headerBuffer[bytesRead - 3u] == '\n' &&
            headerBuffer[bytesRead - 2u] == '\r' &&
            headerBuffer[bytesRead - 1u] == '\n')
            break;
    }
    headerBuffer[bytesRead] = '\0';
    return bytesRead;
}

// Parse HTTP status code from "HTTP/1.x NNN ..." response line.
// Returns -1 on any parse failure.
int parseStatusCode(const char* headers) noexcept
{
    const char* spacePosition = std::strchr(headers, ' ');
    if (spacePosition == nullptr) return -1;

    int statusCode = 0;
    const auto [end, error] = std::from_chars(
        spacePosition + 1, spacePosition + 4, statusCode);
    return (error == std::errc{}) ? statusCode : -1;
}

// Case-insensitive search for a header value in the null-terminated header block.
// Returns pointer to the value (past ": " whitespace), or nullptr if not present.
const char* findHeader(const char*      headers,
                       std::string_view headerName) noexcept
{
    const char* currentPosition = headers;
    while (*currentPosition != '\0')
    {
        // Walk to the end of the current line.
        const char* lineEnd = currentPosition;
        while (*lineEnd != '\r' && *lineEnd != '\n' && *lineEnd != '\0')
            ++lineEnd;

        const std::size_t lineLength = static_cast<std::size_t>(lineEnd - currentPosition);

        // The line must be long enough to contain "headerName:" plus at least
        // one more character for the value.
        if (lineLength > headerName.size() && currentPosition[headerName.size()] == ':')
        {
            bool matches = true;
            for (std::size_t charIndex = 0u;
                 charIndex < headerName.size() && matches; ++charIndex)
            {
                matches = (std::tolower(static_cast<unsigned char>(currentPosition[charIndex])) ==
                           std::tolower(static_cast<unsigned char>(headerName[charIndex])));
            }
            if (matches)
            {
                const char* value = currentPosition + headerName.size() + 1u;  // skip ':'
                while (*value == ' ' || *value == '\t') ++value;   // skip whitespace
                return value;
            }
        }

        // Advance past \r\n (handles both \r\n and bare \n).
        currentPosition = lineEnd;
        if (*currentPosition == '\r') ++currentPosition;
        if (*currentPosition == '\n') ++currentPosition;
    }
    return nullptr;
}

// Read exactly byteCount bytes from TLS into buffer.  Returns true on success.
bool readExact(TlsConnection& tlsConnection, char* buffer, std::size_t byteCount) noexcept
{
    std::size_t totalRead = 0u;
    while (totalRead < byteCount)
    {
        const int result = tlsConnection.receiveBytes(
            reinterpret_cast<uint8_t*>(buffer + totalRead),
            byteCount - totalRead);
        if (result <= 0) return false;
        totalRead += static_cast<std::size_t>(result);
    }
    return true;
}

// Read bytes until \r\n, store result without the line ending.
// Returns true on success; the line is null-terminated.
// Null-terminates lineBuffer even on failure so the buffer is always safe
// to inspect (though callers must still check the return value).
bool readLine(TlsConnection& tlsConnection, char* lineBuffer, std::size_t bufferCapacity) noexcept
{
    std::size_t length = 0u;
    while (length < bufferCapacity - 1u)
    {
        if (tlsConnection.receiveBytes(
                reinterpret_cast<uint8_t*>(lineBuffer + length), 1u) <= 0)
        {
            lineBuffer[length] = '\0';  // null-terminate even on I/O failure
            return false;
        }
        ++length;

        if (length >= 2u &&
            lineBuffer[length - 2u] == '\r' &&
            lineBuffer[length - 1u] == '\n')
        {
            lineBuffer[length - 2u] = '\0';  // strip \r\n
            return true;
        }
    }
    lineBuffer[length] = '\0';  // null-terminate on buffer exhaustion
    return false;
}

}  // namespace

// ---------------------------------------------------------------------------
// detail::decodeChunkedBody — pure decoder, exposed for unit testing
// ---------------------------------------------------------------------------

namespace detail {

std::string decodeChunkedBody(std::string_view rawChunkedData)
{
    std::string    result;
    const char* current = rawChunkedData.data();
    const char* end     = rawChunkedData.data() + rawChunkedData.size();

    while (current < end)
    {
        // Find the end of the chunk-size line.
        const char* sizeLineStart = current;
        while (current < end && *current != '\r' && *current != '\n')
            ++current;

        if (current >= end)
            return {};  // malformed: no line ending

        // Parse the hex chunk size (chunk extensions after ';' are ignored
        // because from_chars stops at the first non-hex character).
        std::size_t chunkSize = 0u;
        const auto [parseEnd, parseError] =
            std::from_chars(sizeLineStart, current, chunkSize, 16);
        if (parseError != std::errc{})
            return {};  // malformed: invalid hex size

        // Skip \r\n after the size line.
        if (current < end && *current == '\r') ++current;
        if (current < end && *current == '\n') ++current;

        if (chunkSize == 0u)
            break;  // final zero-length chunk → end of body

        if (current + chunkSize > end)
            return {};  // malformed: chunk data extends beyond buffer

        result.append(current, chunkSize);
        current += chunkSize;

        // Skip the trailing \r\n after the chunk data.
        if (current < end && *current == '\r') ++current;
        if (current < end && *current == '\n') ++current;
    }

    return result;
}

}  // namespace detail

// ---------------------------------------------------------------------------
// HttpRestClient::get
// ---------------------------------------------------------------------------

HttpResponse HttpRestClient::get(std::string_view hostname,
                                  std::string_view path) noexcept
{
    // -----------------------------------------------------------------------
    // 1. Open a fresh TLS connection (one connection per request).
    // -----------------------------------------------------------------------
    TlsConnection tlsConnection;
    if (timeoutMs_ > 0)
        tlsConnection.setTimeout(timeoutMs_);
    if (tlsConnection.connect(hostname, "443") != TlsResult::Success)
        return { -1, {} };

    // -----------------------------------------------------------------------
    // 2. Build and send the HTTP GET request.
    //    "Connection: close" tells the server to close after the response,
    //    which allows the fallback body-read-until-EOF path.
    // -----------------------------------------------------------------------
    char requestBuffer[512];
    const int requestLength = std::snprintf(
        requestBuffer, sizeof(requestBuffer),
        "GET %.*s HTTP/1.1\r\n"
        "Host: %.*s\r\n"
        "Accept: application/json\r\n"
        "Connection: close\r\n"
        "\r\n",
        static_cast<int>(path.size()),     path.data(),
        static_cast<int>(hostname.size()), hostname.data());

    if (requestLength <= 0 ||
        static_cast<std::size_t>(requestLength) >= sizeof(requestBuffer))
        return { -1, {} };

    if (tlsConnection.sendBytes(reinterpret_cast<const uint8_t*>(requestBuffer),
                      static_cast<std::size_t>(requestLength)) != TlsResult::Success)
        return { -1, {} };

    // -----------------------------------------------------------------------
    // 3. Read response headers.
    // -----------------------------------------------------------------------
    static constexpr std::size_t kHeaderBufferCapacity = 4096u;
    char         headerBuffer[kHeaderBufferCapacity];
    const std::size_t headerLength =
        readHeaders(tlsConnection, headerBuffer, kHeaderBufferCapacity);
    if (headerLength == 0u)
        return { -1, {} };

    // -----------------------------------------------------------------------
    // 4. Parse HTTP status code.
    // -----------------------------------------------------------------------
    const int statusCode = parseStatusCode(headerBuffer);
    if (statusCode == -1)
        return { -1, {} };

    // -----------------------------------------------------------------------
    // 5. Determine body transfer method.
    //    Binance uses chunked encoding for most API responses.
    // -----------------------------------------------------------------------
    const char* transferEncodingValue = findHeader(headerBuffer, "transfer-encoding");
    const bool  isChunked             = (transferEncodingValue != nullptr &&
                                         std::strncmp(transferEncodingValue, "chunked", 7) == 0);

    const char* contentLengthValue = findHeader(headerBuffer, "content-length");
    long        contentLength      = -1L;
    if (contentLengthValue != nullptr)
        contentLength = std::strtol(contentLengthValue, nullptr, 10);

    // -----------------------------------------------------------------------
    // 6. Read the response body.
    // -----------------------------------------------------------------------
    std::string body;

    if (isChunked)
    {
        // Chunked transfer encoding: read "hex-size\r\ndata\r\n" until "0\r\n".
        static constexpr std::size_t kChunkSizeLineCapacity = 32u;
        char chunkSizeLine[kChunkSizeLineCapacity];

        while (true)
        {
            if (!readLine(tlsConnection, chunkSizeLine, kChunkSizeLineCapacity))
                return { -1, {} };

            std::size_t chunkSize = 0u;
            const auto [parseEnd, parseError] =
                std::from_chars(chunkSizeLine,
                                chunkSizeLine + std::strlen(chunkSizeLine),
                                chunkSize, 16);
            if (parseError != std::errc{})
                return { -1, {} };

            if (chunkSize == 0u)
                break;  // final chunk

            // Resize body to accommodate the new chunk, then read directly into it.
            const std::size_t previousBodySize = body.size();
            body.resize(previousBodySize + chunkSize);
            if (!readExact(tlsConnection, body.data() + previousBodySize, chunkSize))
                return { -1, {} };

            // Consume the trailing \r\n after the chunk data.
            char chunkTrailingBytes[2];
            if (!readExact(tlsConnection, chunkTrailingBytes, 2u))
                return { -1, {} };
        }
    }
    else if (contentLength > 0L)
    {
        // Content-Length: read exactly that many bytes.
        body.resize(static_cast<std::size_t>(contentLength));
        if (!readExact(tlsConnection, body.data(), static_cast<std::size_t>(contentLength)))
            return { -1, {} };
    }
    else
    {
        // Fallback: read until the connection closes
        static constexpr std::size_t kBlockSize = 4096u;
        char readBlock[kBlockSize];
        while (true)
        {
            const int bytesRead =
                tlsConnection.receiveBytes(reinterpret_cast<uint8_t*>(readBlock), kBlockSize);
            if (bytesRead <= 0) break;
            body.append(readBlock, static_cast<std::size_t>(bytesRead));
        }
    }

    return { statusCode, std::move(body) };
}

}  // namespace arbitrage::network
