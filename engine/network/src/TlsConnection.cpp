#include "network/inc/TlsConnection.hpp"

// OpenSSL headers are confined to this translation unit.
// Nothing in the rest of the codebase knows that OpenSSL exists.
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/x509.h>

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cstring>
#include <string>

namespace arbitrage::network {

// ---------------------------------------------------------------------------
// tlsResultToString
// ---------------------------------------------------------------------------

const char* tlsResultToString(TlsResult result) noexcept
{
    switch (result)
    {
        case TlsResult::Success:                      return "Success";
        case TlsResult::ResolveFailed:                return "ResolveFailed";
        case TlsResult::ConnectionFailed:             return "ConnectionFailed";
        case TlsResult::HandshakeFailed:              return "HandshakeFailed";
        case TlsResult::CertificateVerificationFailed:return "CertificateVerificationFailed";
        case TlsResult::SendFailed:                   return "SendFailed";
        case TlsResult::ReceiveFailed:                return "ReceiveFailed";
        case TlsResult::PeerClosed:                   return "PeerClosed";
        case TlsResult::NotConnected:                 return "NotConnected";
    }
    return "UnknownTlsResult";
}

// ---------------------------------------------------------------------------
// connect
// ---------------------------------------------------------------------------

TlsResult TlsConnection::connect(std::string_view hostname,
                                  std::string_view port) noexcept
{
    // Clean up any previous connection before attempting a new one.
    // Without this, re-calling connect() on an already-connected object would
    // silently leak the old socket fd and OpenSSL objects.
    close();

    // std::string_view is not guaranteed to be null-terminated; the POSIX
    // C API requires null-terminated strings.
    const std::string hostnameStr{ hostname };
    const std::string portStr{ port };

    // -----------------------------------------------------------------------
    // 1. Resolve hostname → list of addresses to try.
    // -----------------------------------------------------------------------
    struct addrinfo hints{};
    hints.ai_family   = AF_UNSPEC;      // accept IPv4 or IPv6
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    struct addrinfo* addrInfoList = nullptr;
    if (::getaddrinfo(hostnameStr.c_str(), portStr.c_str(), &hints, &addrInfoList) != 0)
        return TlsResult::ResolveFailed;

    // -----------------------------------------------------------------------
    // 2. Iterate resolved addresses; stop at the first successful TCP connect.
    // -----------------------------------------------------------------------
    int newSocketFileDescriptor = -1;
    for (const struct addrinfo* candidateAddress = addrInfoList;
         candidateAddress != nullptr;
         candidateAddress = candidateAddress->ai_next)
    {
        newSocketFileDescriptor = ::socket(candidateAddress->ai_family,
                               candidateAddress->ai_socktype,
                               candidateAddress->ai_protocol);
        if (newSocketFileDescriptor < 0)
            continue;

        // Disable Nagle's algorithm: outgoing SUBSCRIBE and PONG frames are
        // sent immediately rather than buffered for up to 40 ms by the OS.
        const int noDelayFlag = 1;
        ::setsockopt(newSocketFileDescriptor, IPPROTO_TCP, TCP_NODELAY,
                     &noDelayFlag, static_cast<socklen_t>(sizeof(noDelayFlag)));

        if (::connect(newSocketFileDescriptor, candidateAddress->ai_addr, candidateAddress->ai_addrlen) == 0)
            break;          // connected successfully

        ::close(newSocketFileDescriptor);
        newSocketFileDescriptor = -1;
    }
    ::freeaddrinfo(addrInfoList);

    if (newSocketFileDescriptor < 0)
        return TlsResult::ConnectionFailed;

    socketFd_ = newSocketFileDescriptor;

    // Apply socket-level read/write timeouts before the TLS handshake so that
    // every SSL_read / SSL_write call is bounded.  Protects the OrderIoThread
    // from blocking indefinitely on a hung exchange connection.
    if (timeoutMs_ > 0)
    {
        struct timeval socketTimeout{};
        socketTimeout.tv_sec  = timeoutMs_ / 1000;
        socketTimeout.tv_usec = (timeoutMs_ % 1000) * 1000;
        ::setsockopt(socketFd_, SOL_SOCKET, SO_RCVTIMEO,
                     &socketTimeout, static_cast<socklen_t>(sizeof(socketTimeout)));
        ::setsockopt(socketFd_, SOL_SOCKET, SO_SNDTIMEO,
                     &socketTimeout, static_cast<socklen_t>(sizeof(socketTimeout)));
    }

    // -----------------------------------------------------------------------
    // 3. Create TLS context with full peer certificate verification.
    //    Assign to member immediately so that close() cleans up correctly on
    //    any subsequent failure — all failure paths below just call close().
    // -----------------------------------------------------------------------
    sslContext_ = SSL_CTX_new(TLS_client_method());
    if (sslContext_ == nullptr)
    {
        close();
        return TlsResult::HandshakeFailed;
    }
    SSL_CTX* sslContext = static_cast<SSL_CTX*>(sslContext_);

    // Load the system CA certificate bundle (e.g. /etc/ssl/certs on Ubuntu).
    SSL_CTX_set_default_verify_paths(sslContext);

    // Require the peer to present a valid certificate.
    SSL_CTX_set_verify(sslContext, SSL_VERIFY_PEER, nullptr);

    // -----------------------------------------------------------------------
    // 4. Create the SSL object, attach it to the socket, set SNI hostname.
    //    Assign to member immediately so close() handles cleanup on failure.
    // -----------------------------------------------------------------------
    ssl_ = SSL_new(sslContext);
    if (ssl_ == nullptr)
    {
        close();
        return TlsResult::HandshakeFailed;
    }
    SSL* sslHandle = static_cast<SSL*>(ssl_);

    SSL_set_fd(sslHandle, socketFd_);

    // Server Name Indication — required for virtual-host TLS (Binance uses it).
    // The cast is necessary because the OpenSSL macro's signature predates C++
    // const-correctness; the underlying string is never modified.
    SSL_set_tlsext_host_name(sslHandle, const_cast<char*>(hostnameStr.c_str()));

    // -----------------------------------------------------------------------
    // 5. Perform TLS handshake.
    // -----------------------------------------------------------------------
    if (SSL_connect(sslHandle) != 1)
    {
        // Capture the verify result before close() releases the SSL object.
        const long verifyResult = SSL_get_verify_result(sslHandle);
        close();
        return (verifyResult != X509_V_OK)
            ? TlsResult::CertificateVerificationFailed
            : TlsResult::HandshakeFailed;
    }

    return TlsResult::Success;
}

// ---------------------------------------------------------------------------
// sendBytes
// ---------------------------------------------------------------------------

TlsResult TlsConnection::sendBytes(const uint8_t* buffer,
                                    std::size_t    byteCount) noexcept
{
    if (!isConnected())
        return TlsResult::NotConnected;

    SSL* sslHandle = static_cast<SSL*>(ssl_);

    std::size_t bytesSent = 0;
    while (bytesSent < byteCount)
    {
        const int written = SSL_write(sslHandle,
                                      buffer + bytesSent,
                                      static_cast<int>(byteCount - bytesSent));
        if (written <= 0)
        {
            // On a blocking socket SSL_ERROR_WANT_WRITE should not occur,
            // but guard anyway to avoid an infinite loop.
            const int sslError = SSL_get_error(sslHandle, written);
            if (sslError == SSL_ERROR_WANT_WRITE)
                continue;
            return TlsResult::SendFailed;
        }
        bytesSent += static_cast<std::size_t>(written);
    }
    return TlsResult::Success;
}

// ---------------------------------------------------------------------------
// receiveBytes
// ---------------------------------------------------------------------------

int TlsConnection::receiveBytes(uint8_t* buffer, std::size_t maxBytes) noexcept
{
    if (!isConnected())
        return -1;

    SSL* sslHandle = static_cast<SSL*>(ssl_);
    const int bytesRead = SSL_read(sslHandle,
                                   buffer,
                                   static_cast<int>(maxBytes));
    if (bytesRead == 0)
        return 0;   // peer sent TLS close_notify

    if (bytesRead < 0)
    {
        const int sslError = SSL_get_error(sslHandle, bytesRead);
        // WANT_READ / WANT_WRITE are transient (TLS renegotiation on a blocking
        // socket, or future epoll integration in Phase B).  The connection
        // remains valid — callers check isConnected() to distinguish a transient
        // retry from a fatal disconnect.
        if (sslError != SSL_ERROR_WANT_READ && sslError != SSL_ERROR_WANT_WRITE)
            close();  // fatal I/O error: mark the connection as dead
        return -1;
    }
    return bytesRead;
}

// ---------------------------------------------------------------------------
// close
// ---------------------------------------------------------------------------

void TlsConnection::close() noexcept
{
    if (ssl_ != nullptr)
    {
        // SSL_shutdown sends the TLS close_notify alert to the peer.
        // The return value is intentionally ignored on close.
        SSL_shutdown(static_cast<SSL*>(ssl_));
        SSL_free(static_cast<SSL*>(ssl_));
        ssl_ = nullptr;
    }
    if (sslContext_ != nullptr)
    {
        SSL_CTX_free(static_cast<SSL_CTX*>(sslContext_));
        sslContext_ = nullptr;
    }
    if (socketFd_ >= 0)
    {
        ::close(socketFd_);
        socketFd_ = -1;
    }
}

// ---------------------------------------------------------------------------
// isConnected
// ---------------------------------------------------------------------------

bool TlsConnection::isConnected() const noexcept
{
    return ssl_ != nullptr && socketFd_ >= 0;
}

}  // namespace arbitrage::network
