#include "broker/inc/BalanceChecker.hpp"
#include "network/inc/TlsConnection.hpp"

#include <cstdio>
#include <cstring>
#include <string>

namespace arbitrage::broker {

using namespace arbitrage::exchange;
using namespace arbitrage::strategy;
using namespace arbitrage::book;
using namespace arbitrage::network;

// ---------------------------------------------------------------------------
// File-local helpers
// ---------------------------------------------------------------------------

namespace {

constexpr std::string_view kMainnetHost = "api.binance.com";
constexpr std::string_view kTestnetHost = "testnet.binance.vision";

// Send an authenticated REST GET request and return the response body.
std::string authenticatedGet(std::string_view host,
                              std::string_view apiKey,
                              std::string_view path) noexcept
{
    TlsConnection tlsConnection;
    if (tlsConnection.connect(host, "443") != TlsResult::Success)
        return {};

    std::string request;
    request.reserve(512u);
    request += "GET ";
    request += path;
    request += " HTTP/1.1\r\nHost: ";
    request += host;
    request += "\r\nX-MBX-APIKEY: ";
    request += apiKey;
    request += "\r\nConnection: close\r\n\r\n";

    if (tlsConnection.sendBytes(
            reinterpret_cast<const uint8_t*>(request.data()),
            request.size()) != TlsResult::Success)
        return {};

    constexpr std::size_t kBufSize = 32'768u;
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

// Parse a decimal string to integer lots.
int64_t parseDecimalLots(const char* str, int64_t factor) noexcept
{
    if (str == nullptr || *str == '\0') return 0;
    const char* ptr = str;
    int64_t intPart = 0;
    while (*ptr >= '0' && *ptr <= '9') intPart = intPart * 10 + (*ptr++ - '0');
    int64_t result = intPart * factor;
    if (*ptr != '.') return result;
    ++ptr;
    int64_t rem = factor;
    while (*ptr >= '0' && *ptr <= '9' && rem > 1)
    {
        rem /= 10;
        result += (*ptr - '0') * rem;
        ++ptr;
    }
    return result;
}

// Extract the "free" balance for a given asset from /api/v3/account response.
// The response contains: {"balances":[{"asset":"USDT","free":"100.00",...},...]}
std::string extractFreeBalance(const std::string& json, const char* asset) noexcept
{
    // Find the "asset":"SYMBOL" occurrence.
    std::string assetSearch = "\"asset\":\"";
    assetSearch += asset;
    assetSearch += "\"";
    const auto assetPos = json.find(assetSearch);
    if (assetPos == std::string::npos) return {};

    // Find "free":"NNN" after the asset name (within the same balance object).
    const auto freePos = json.find("\"free\":\"", assetPos);
    if (freePos == std::string::npos) return {};
    const auto start = freePos + 8u;
    const auto end   = json.find('"', start);
    return (end == std::string::npos) ? std::string{} : json.substr(start, end - start);
}

}  // namespace

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

BalanceChecker::BalanceChecker(
    const BinanceAuthenticator& authenticator,
    bool                         useTestnet)
    : authenticator_{ authenticator }
    , useTestnet_{ useTestnet }
{}

// ---------------------------------------------------------------------------
// refresh
// ---------------------------------------------------------------------------

bool BalanceChecker::refresh() noexcept
{
    if (!authenticator_.isLoaded())
        return false;

    // Build signed query string (timestamp + signature).
    std::string queryParams;
    if (!authenticator_.signQueryString(queryParams))
        return false;

    const std::string_view host = useTestnet_ ? kTestnetHost : kMainnetHost;
    const std::string path = std::string{ "/api/v3/account?" } + queryParams;

    const std::string body = authenticatedGet(host, authenticator_.apiKey(), path);
    if (body.empty())
    {
        std::fprintf(stderr, "[BalanceChecker] Failed to fetch account balances\n");
        return false;
    }

    const std::string usdtStr = extractFreeBalance(body, "USDT");
    const std::string ethStr  = extractFreeBalance(body, "ETH");
    const std::string btcStr  = extractFreeBalance(body, "BTC");

    balance_.usdtFreeQuantityTicks = parseDecimalLots(usdtStr.c_str(), kPriceFactor_BtcUsdt);
    balance_.ethFreeQuantityLots   = parseDecimalLots(ethStr.c_str(),  kQuantityFactor_EthUsdt);
    balance_.btcFreeQuantityLots   = parseDecimalLots(btcStr.c_str(),  kQuantityFactor_BtcUsdt);
    balance_.loaded                = true;

    std::printf("[BalanceChecker] USDT=%lld ticks  ETH=%lld lots  BTC=%lld lots\n",
                static_cast<long long>(balance_.usdtFreeQuantityTicks),
                static_cast<long long>(balance_.ethFreeQuantityLots),
                static_cast<long long>(balance_.btcFreeQuantityLots));
    return true;
}

// ---------------------------------------------------------------------------
// canAttemptTrade
// ---------------------------------------------------------------------------

bool BalanceChecker::canAttemptTrade(
    const TriangularOpportunity& opportunity,
    const CrossRateSnapshot&     snapshot) const noexcept
{
    if (!balance_.loaded)
        return true;  // no balance data → allow (StartupSafety caught issues at boot)

    // Apply 105% safety margin: need 5% more than the computed notional to
    // account for price movement since the balance was fetched.
    const int64_t requiredTicks = opportunity.maximumNotionalUsdtTicks +
        (opportunity.maximumNotionalUsdtTicks / 20);  // +5%

    if (opportunity.direction == strategy::TradeDirection::AToB)
    {
        // Leg 1 is BUY ETHUSDT — costs USDT.
        static_cast<void>(snapshot);
        return balance_.usdtFreeQuantityTicks >= requiredTicks;
    }
    else
    {
        // Leg 1 is BUY ETHBTC — costs BTC.
        // Convert USDT notional to BTC lots: notional_USDT / btcUsdtAsk.
        if (snapshot.btcUsdtBestAskPriceTicks <= 0)
            return true;  // can't compute → allow

        const int64_t btcRequiredLots =
            requiredTicks * kQuantityFactor_BtcUsdt / snapshot.btcUsdtBestAskPriceTicks;
        return balance_.btcFreeQuantityLots >= btcRequiredLots;
    }
}

const AccountBalance& BalanceChecker::balance() const noexcept
{
    return balance_;
}

}  // namespace arbitrage::broker
