#include "broker/inc/ListenKeyManager.hpp"
#include "network/inc/TlsConnection.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>

namespace arbitrage::broker {

using namespace arbitrage::network;
using namespace std::chrono;

// ---------------------------------------------------------------------------
// File-local constants
// ---------------------------------------------------------------------------

namespace {

constexpr std::string_view kTestnetHost  = "testnet.binance.vision";
constexpr std::string_view kMainnetHost  = "api.binance.com";
constexpr std::string_view kUdsPath      = "/api/v3/userDataStream";

// Send an authenticated request (no signature — only X-MBX-APIKEY header).
// method: "POST" or "PUT". Returns the response body, empty on failure.
std::string sendUdsRequest(std::string_view host,
                            std::string_view apiKey,
                            std::string_view method,
                            std::string_view path) noexcept
{
    TlsConnection tlsConnection;
    if (tlsConnection.connect(host, "443") != TlsResult::Success)
        return {};

    std::string request;
    request.reserve(256u);
    request += method;
    request += ' ';
    request += path;
    request += " HTTP/1.1\r\nHost: ";
    request += host;
    request += "\r\nX-MBX-APIKEY: ";
    request += apiKey;
    request += "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";

    if (tlsConnection.sendBytes(
            reinterpret_cast<const uint8_t*>(request.data()),
            request.size()) != TlsResult::Success)
        return {};

    constexpr std::size_t kBufSize = 4096u;
    std::string response;
    response.resize(kBufSize);
    std::size_t totalRead = 0u;
    int bytesRead = 0;
    while (totalRead < kBufSize - 1u)
    {
        bytesRead = tlsConnection.receiveBytes(
            reinterpret_cast<uint8_t*>(response.data() + totalRead),
            kBufSize - 1u - totalRead);
        if (bytesRead <= 0) break;
        totalRead += static_cast<std::size_t>(bytesRead);
    }
    response.resize(totalRead);

    const auto bodyStart = response.find("\r\n\r\n");
    return (bodyStart == std::string::npos) ? std::string{} :
           response.substr(bodyStart + 4u);
}

// Extract listenKey from {"listenKey":"..."} JSON.
std::string extractListenKey(const std::string& json) noexcept
{
    const auto pos = json.find("\"listenKey\":\"");
    if (pos == std::string::npos) return {};
    const auto start = pos + 13u;
    const auto end   = json.find('"', start);
    return (end == std::string::npos) ? std::string{} :
           json.substr(start, end - start);
}

}  // namespace

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

ListenKeyManager::ListenKeyManager(
    const BinanceAuthenticator& authenticator,
    bool                         useTestnet)
    : authenticator_{ authenticator }
    , useTestnet_{ useTestnet }
{}

ListenKeyManager::~ListenKeyManager() noexcept
{
    stop();
}

// ---------------------------------------------------------------------------
// obtain
// ---------------------------------------------------------------------------

bool ListenKeyManager::obtain() noexcept
{
    if (!authenticator_.isLoaded())
        return false;

    const std::string_view host = useTestnet_ ? kTestnetHost : kMainnetHost;
    const std::string body = sendUdsRequest(host, authenticator_.apiKey(), "POST", kUdsPath);
    if (body.empty())
    {
        std::fprintf(stderr, "[ListenKeyManager] Failed to obtain listen key\n");
        return false;
    }

    listenKey_ = extractListenKey(body);
    if (listenKey_.empty())
    {
        std::fprintf(stderr, "[ListenKeyManager] Could not parse listen key from: %s\n",
                     body.c_str());
        return false;
    }

    std::printf("[ListenKeyManager] Listen key obtained (%zu chars)\n", listenKey_.size());
    return true;
}

// ---------------------------------------------------------------------------
// keepAlive
// ---------------------------------------------------------------------------

bool ListenKeyManager::keepAlive() noexcept
{
    if (listenKey_.empty() || !authenticator_.isLoaded())
        return false;

    const std::string_view host = useTestnet_ ? kTestnetHost : kMainnetHost;
    std::string path = std::string{ kUdsPath } + "?listenKey=" + listenKey_;

    const std::string body = sendUdsRequest(host, authenticator_.apiKey(), "PUT", path);
    return !body.empty();
}

// ---------------------------------------------------------------------------
// start / stop / keepAliveLoop
// ---------------------------------------------------------------------------

void ListenKeyManager::start() noexcept
{
    shouldStop_.store(false, std::memory_order_relaxed);
    thread_ = std::thread([this]() noexcept { keepAliveLoop(); });
}

void ListenKeyManager::stop() noexcept
{
    if (!thread_.joinable()) return;
    shouldStop_.store(true, std::memory_order_release);
    thread_.join();
}

void ListenKeyManager::keepAliveLoop() noexcept
{
    // Send a keep-alive every 30 minutes (listen key expires after 60 min).
    constexpr auto kKeepAliveInterval = minutes{ 30 };
    auto nextKeepAlive = steady_clock::now() + kKeepAliveInterval;

    while (!shouldStop_.load(std::memory_order_relaxed))
    {
        std::this_thread::sleep_for(seconds{ 10 });

        if (steady_clock::now() >= nextKeepAlive)
        {
            if (!keepAlive())
                std::fprintf(stderr, "[ListenKeyManager] Keep-alive failed\n");
            nextKeepAlive = steady_clock::now() + kKeepAliveInterval;
        }
    }
}

const std::string& ListenKeyManager::listenKey() const noexcept
{
    return listenKey_;
}

}  // namespace arbitrage::broker
