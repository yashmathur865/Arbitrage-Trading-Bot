#pragma once

// HttpRestClient.hpp — synchronous HTTPS GET client for cold-path REST calls.
//
// Used exclusively at engine startup (order-book snapshot fetches) and during
// order-book resynchronisation.  Never called from the hot path.
//
// Each call opens a fresh TlsConnection, sends one HTTP/1.1 GET request, reads
// the complete response body, and closes the connection.  No keep-alive,
// no connection pooling, no pipelining — this path runs three times at startup
// and heap allocation (std::string body) is deliberate and acceptable.
//
// Supports both Transfer-Encoding: chunked and Content-Length response bodies.
// If neither is present, falls back to reading until connection close.
//
// detail::decodeChunkedBody is exposed for offline unit testing.

#include <string>
#include <string_view>

namespace arbitrage::network {

// ---------------------------------------------------------------------------
struct HttpResponse
{
    int         statusCode{ -1 };  // HTTP status code, or -1 on any network failure
    std::string body;              // complete response body (JSON text)
};

// ---------------------------------------------------------------------------
// Exposed for offline unit testing of the chunked transfer-encoding decoder.
// ---------------------------------------------------------------------------
namespace detail {

// Decode a complete HTTP/1.1 chunked-encoded body.
// Input:  raw bytes in the wire format  "<hex-size>\r\n<data>\r\n ... 0\r\n\r\n"
// Output: assembled payload, or empty string on malformed input.
[[nodiscard]] std::string decodeChunkedBody(std::string_view rawChunkedData);

}  // namespace detail

// ---------------------------------------------------------------------------
class HttpRestClient
{
public:
    // Socket read/write timeout in ms applied to every call (0 = none, the default).
    // The timeout bounds each read, not the whole response; callers that must never
    // stall (the exchange-rules guard) also enforce an overall deadline themselves.
    void setTimeoutMs(int timeoutMs) noexcept { timeoutMs_ = timeoutMs; }

    // Performs: TLS connect to hostname:443 → HTTP GET path → read body → close.
    // On any network or protocol failure returns statusCode = -1.
    [[nodiscard]] HttpResponse get(std::string_view hostname,
                                   std::string_view path) noexcept;

private:
    int timeoutMs_{ 0 };
};

}  // namespace arbitrage::network
