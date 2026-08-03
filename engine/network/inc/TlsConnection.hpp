#pragma once

// TlsConnection.hpp — blocking TLS/TCP client, the only place in the engine
// that touches OpenSSL.
//
// Abstraction contract:
//   Nothing above this layer ever calls SSL_*, BIO_*, or raw POSIX socket
//   functions.  OpenSSL headers are NOT included here — the SSL_CTX and SSL
//   objects are stored as opaque void* pointers, keeping the implementation
//   detail private to TlsConnection.cpp.
//
// Threading model:
//   All methods are I/O-thread only.  The hot thread never touches a
//   TlsConnection.  connect() is a cold-path startup call; sendBytes() and
//   receiveBytes() are hot-path-adjacent (I/O thread inner loop).
//
// Error model:
//   Every function returns a TlsResult.  No exceptions, no asserts on the
//   I/O path.  On error: log the result via AsyncLogger and reconnect.

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace arbitrage::network {

// ---------------------------------------------------------------------------
enum class TlsResult : uint8_t
{
    Success,
    ResolveFailed,                  // getaddrinfo returned an error
    ConnectionFailed,               // TCP connect() failed to all resolved addresses
    HandshakeFailed,                // OpenSSL setup or SSL_connect() failed
    CertificateVerificationFailed,  // peer certificate did not verify against CA bundle
    SendFailed,                     // SSL_write() returned an error
    ReceiveFailed,                  // SSL_read() returned an error
    PeerClosed,                     // remote side sent a TLS close_notify
    NotConnected,                   // method called on an unconnected object
};

// Returns a human-readable C-string label for logging (never null).
[[nodiscard]] const char* tlsResultToString(TlsResult result) noexcept;

// ---------------------------------------------------------------------------
class TlsConnection
{
    int   socketFd_{ -1 };          // POSIX file descriptor, -1 = not open
    void* sslContext_{ nullptr };   // SSL_CTX* — opaque to keep OpenSSL out of header
    void* ssl_{ nullptr };          // SSL*     — opaque
    int   timeoutMs_{ 0 };          // SO_RCVTIMEO / SO_SNDTIMEO applied after connect

public:
    TlsConnection()  = default;
    ~TlsConnection() { close(); }

    TlsConnection(const TlsConnection&)            = delete;
    TlsConnection& operator=(const TlsConnection&) = delete;

    // Set a read/write timeout applied to every subsequent SSL_read / SSL_write
    // call.  Must be called before connect().  0 = no timeout (default).
    // On timeout, receiveBytes returns -1 and sendBytes returns SendFailed.
    void setTimeout(int timeoutMs) noexcept { timeoutMs_ = timeoutMs; }

    // -----------------------------------------------------------------------
    // connect — resolves hostname via getaddrinfo, creates a TCP socket,
    // sets TCP_NODELAY, connects, then performs the full TLS handshake with
    // peer certificate verification against the system CA bundle.
    //
    // TCP_NODELAY rationale: disables Nagle's algorithm so outgoing frames
    // (WebSocket SUBSCRIBE message, PONG responses) are dispatched immediately
    // without the OS buffering them for up to 40 ms.
    //
    // Cold path: called once at engine startup per connection.
    // -----------------------------------------------------------------------
    [[nodiscard]] TlsResult connect(std::string_view hostname,
                                    std::string_view port) noexcept;

    // -----------------------------------------------------------------------
    // sendBytes — sends exactly byteCount bytes from buffer.
    // Loops internally until all bytes are delivered or an error occurs.
    // Blocks until complete.  I/O thread only.
    // -----------------------------------------------------------------------
    [[nodiscard]] TlsResult sendBytes(const uint8_t* buffer,
                                      std::size_t    byteCount) noexcept;

    // -----------------------------------------------------------------------
    // receiveBytes — reads up to maxBytes into buffer.
    // Returns:  > 0   number of bytes written to buffer
    //           = 0   peer closed the connection cleanly
    //           < 0   error (call isConnected() to check state)
    // Blocks until at least one byte arrives.  I/O thread only.
    // -----------------------------------------------------------------------
    [[nodiscard]] int receiveBytes(uint8_t*    buffer,
                                   std::size_t maxBytes) noexcept;

    // -----------------------------------------------------------------------
    // close — sends TLS close_notify, closes the TCP socket, and frees all
    // OpenSSL resources.  Safe to call multiple times (idempotent).
    // -----------------------------------------------------------------------
    void close() noexcept;

    [[nodiscard]] bool isConnected() const noexcept;
};

}  // namespace arbitrage::network
