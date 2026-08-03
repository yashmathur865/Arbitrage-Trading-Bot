#include "broker/inc/BinanceOrderRestClient.hpp"
#include "network/inc/TlsConnection.hpp"

#include "exchange/inc/BinanceTypes.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

namespace arbitrage::broker {

using namespace arbitrage::exchange;
using namespace arbitrage::network;

// ---------------------------------------------------------------------------
// File-local constants and helpers
// ---------------------------------------------------------------------------

namespace {

static constexpr std::string_view kTestnetHost    = "testnet.binance.vision";
static constexpr std::string_view kMainnetHost    = "api.binance.com";
static constexpr std::string_view kOrderPath      = "/api/v3/order";
static constexpr std::string_view kOpenOrdersPath = "/api/v3/openOrders";

// Map SymbolId to Binance symbol name.
constexpr std::string_view symbolIdToString(SymbolId symbolId) noexcept
{
    switch (symbolId)
    {
        case SymbolId::BtcUsdt: return "BTCUSDT";
        case SymbolId::EthUsdt: return "ETHUSDT";
        case SymbolId::EthBtc:  return "ETHBTC";
        default:                return "";
    }
}

// Convert integer lots to decimal string with the correct step-size precision.
// Returns number of characters written (excluding null terminator).
int lotsToQuantityString(SymbolId symbolId, int64_t quantityLots,
                         char* buffer, std::size_t bufferSize) noexcept
{
    switch (symbolId)
    {
        case SymbolId::BtcUsdt:
            // kQuantityFactor_BtcUsdt = 100,000 → 5 decimal places
            return std::snprintf(buffer, bufferSize, "%.5f",
                                 static_cast<double>(quantityLots) / 100'000.0);
        case SymbolId::EthUsdt:
        case SymbolId::EthBtc:
            // kQuantityFactor_Eth* = 10,000 → 4 decimal places
            return std::snprintf(buffer, bufferSize, "%.4f",
                                 static_cast<double>(quantityLots) / 10'000.0);
        default:
            return 0;
    }
}

// Parse a uint64_t field from JSON: "fieldName":12345
uint64_t extractJsonUint64(const std::string& json,
                            const char*         fieldName) noexcept
{
    std::string search = "\"";
    search += fieldName;
    search += "\":";
    const auto pos = json.find(search);
    if (pos == std::string::npos) return 0u;
    uint64_t value = 0u;
    std::sscanf(json.c_str() + pos + search.size(), "%llu",
                reinterpret_cast<unsigned long long*>(&value));
    return value;
}

// Parse a quoted string field from JSON: "fieldName":"VALUE"
std::string extractJsonString(const std::string& json,
                               const char*         fieldName) noexcept
{
    std::string search = "\"";
    search += fieldName;
    search += "\":\"";
    const auto pos = json.find(search);
    if (pos == std::string::npos) return {};
    const auto valueStart = pos + search.size();
    const auto valueEnd   = json.find('"', valueStart);
    if (valueEnd == std::string::npos) return {};
    return json.substr(valueStart, valueEnd - valueStart);
}

// Fixed-point decimal string → integer lots.
// Parses "0.00100000" with a given multiplier to produce integer ticks.
// Avoids round-tripping through IEEE-754 double, preventing rounding errors.
int64_t decimalStringToLots(const std::string& str, int64_t multiplier) noexcept
{
    if (str.empty()) return 0;
    const char* ptr = str.c_str();

    int64_t integerPart = 0;
    while (*ptr >= '0' && *ptr <= '9')
        integerPart = integerPart * 10 + (*ptr++ - '0');

    int64_t result = integerPart * multiplier;

    if (*ptr != '.') return result;
    ++ptr;

    int64_t remainingMultiplier = multiplier;
    while (*ptr >= '0' && *ptr <= '9' && remainingMultiplier > 1)
    {
        remainingMultiplier /= 10;
        result += (*ptr - '0') * remainingMultiplier;
        ++ptr;
    }
    return result;
}

// Map Binance status string to OrderStatus enum.
OrderStatus parseOrderStatus(const std::string& statusStr) noexcept
{
    if (statusStr == "NEW")               return OrderStatus::New;
    if (statusStr == "PARTIALLY_FILLED")  return OrderStatus::PartiallyFilled;
    if (statusStr == "FILLED")            return OrderStatus::Filled;
    if (statusStr == "CANCELED")          return OrderStatus::Cancelled;
    if (statusStr == "REJECTED")          return OrderStatus::Rejected;
    if (statusStr == "EXPIRED")           return OrderStatus::Expired;
    return OrderStatus::LocalError;
}

// Count open-orders cancellations from a DELETE /api/v3/openOrders response.
// Count '{' characters — each represents one cancelled order object in the
// array.  More robust than searching for a field name that could appear
// inside error message strings causing false positives.
uint32_t parseOpenOrdersCancelCount(const std::string& body) noexcept
{
    if (body.empty() || body.front() != '[') return 0u;
    uint32_t count = 0u;
    for (const char ch : body)
    {
        if (ch == '{') ++count;
    }
    return count;
}

}  // namespace

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

BinanceOrderRestClient::BinanceOrderRestClient(
    const BinanceAuthenticator& authenticator,
    bool                         useTestnet,
    int                          restTimeoutMs)
    : authenticator_{ authenticator }
    , useTestnet_{ useTestnet }
    , restTimeoutMs_{ restTimeoutMs }
{}

// ---------------------------------------------------------------------------
// sendRequest — low-level HTTP helper
// ---------------------------------------------------------------------------

std::string BinanceOrderRestClient::sendRequest(
    const std::string& method,
    const std::string& pathWithQuery,
    const std::string& body) const noexcept
{
    const std::string_view hostname =
        useTestnet_ ? kTestnetHost : kMainnetHost;

    TlsConnection tlsConnection;
    if (restTimeoutMs_ > 0)
        tlsConnection.setTimeout(restTimeoutMs_);
    if (tlsConnection.connect(hostname, "443") != TlsResult::Success)
        return {};

    // Build the HTTP request.
    std::string request;
    request.reserve(512u);
    request += method;
    request += ' ';
    request += pathWithQuery;
    request += " HTTP/1.1\r\n";
    request += "Host: ";
    request += hostname;
    request += "\r\n";
    request += "X-MBX-APIKEY: ";
    request += authenticator_.apiKey();
    request += "\r\n";

    if (!body.empty())
    {
        request += "Content-Type: application/x-www-form-urlencoded\r\n";
        char contentLengthBuffer[24];
        std::snprintf(contentLengthBuffer, sizeof(contentLengthBuffer),
                      "%zu", body.size());
        request += "Content-Length: ";
        request += contentLengthBuffer;
        request += "\r\n";
    }
    request += "Connection: close\r\n\r\n";
    if (!body.empty())
        request += body;

    // Send the request.
    if (tlsConnection.sendBytes(
            reinterpret_cast<const uint8_t*>(request.data()),
            request.size()) != TlsResult::Success)
        return {};

    // Read the response (headers + body, up to 32 KB).
    constexpr std::size_t kResponseBufferSize = 32'768u;
    std::string response;
    response.resize(kResponseBufferSize);
    std::size_t totalBytesRead = 0u;
    int bytesThisRead = 0;

    while (totalBytesRead < kResponseBufferSize - 1u)
    {
        bytesThisRead = tlsConnection.receiveBytes(
            reinterpret_cast<uint8_t*>(response.data() + totalBytesRead),
            kResponseBufferSize - 1u - totalBytesRead);

        if (bytesThisRead <= 0)
            break;
        totalBytesRead += static_cast<std::size_t>(bytesThisRead);
    }
    response.resize(totalBytesRead);

    // Extract the response body (everything after the blank header line).
    const auto bodyStart = response.find("\r\n\r\n");
    if (bodyStart == std::string::npos)
        return {};

    return response.substr(bodyStart + 4u);
}

// ---------------------------------------------------------------------------
// submitMarketOrder
// ---------------------------------------------------------------------------

OrderResult BinanceOrderRestClient::submitMarketOrder(
    const OrderRequest& request) noexcept
{
    OrderResult result{};
    result.clientOrderId = request.clientOrderId;

    // Build the POST body (URL-encoded key=value pairs).
    const std::string_view symbolName = symbolIdToString(request.symbolId);
    if (symbolName.empty())
        return result;

    char quantityBuffer[32];
    if (lotsToQuantityString(request.symbolId, request.quantityLots,
                              quantityBuffer, sizeof(quantityBuffer)) <= 0)
        return result;

    std::string queryBody;
    queryBody.reserve(256u);
    queryBody += "symbol=";
    queryBody += symbolName;
    queryBody += "&side=";
    queryBody += (request.side == OrderSide::Buy) ? "BUY" : "SELL";
    queryBody += "&type=MARKET";
    queryBody += "&quantity=";
    queryBody += quantityBuffer;
    queryBody += "&newClientOrderId=";
    {
        char clientIdBuffer[24];
        std::snprintf(clientIdBuffer, sizeof(clientIdBuffer), "%llu",
                      static_cast<unsigned long long>(request.clientOrderId));
        queryBody += clientIdBuffer;
    }

    // Sign the body (appends &timestamp=...&signature=...).
    if (!authenticator_.signQueryString(queryBody))
        return result;

    const std::string responseBody =
        sendRequest("POST", std::string{ kOrderPath }, queryBody);

    if (responseBody.empty())
        return result;

    // Parse the response fields.
    result.exchangeOrderId             = extractJsonUint64(responseBody, "orderId");
    result.transactionTimestampMs      = extractJsonUint64(responseBody, "transactTime");
    result.status                      = parseOrderStatus(
        extractJsonString(responseBody, "status"));

    // executedQty and cummulativeQuoteQty are decimal strings; convert to ticks.
    // We store them as-is in the response since the LegRiskStateMachine will
    // interpret them using symbol-specific precision factors.
    // For now, parse as approximate int64_t (multiplied by the price factor).
    // This is refined in Phase 5.6 when the LegRiskStateMachine reads fills.
    const std::string executedQtyStr =
        extractJsonString(responseBody, "executedQty");
    const std::string quoteQtyStr =
        extractJsonString(responseBody, "cummulativeQuoteQty");

    if (!executedQtyStr.empty())
    {
        const int64_t quantityFactor =
            (request.symbolId == SymbolId::BtcUsdt)
                ? kQuantityFactor_BtcUsdt
                : kQuantityFactor_EthUsdt;  // ETHBTC also uses 10,000
        result.executedQuantityLots =
            decimalStringToLots(executedQtyStr, quantityFactor);
    }

    if (!quoteQtyStr.empty())
    {
        // cummulativeQuoteQty is USDT (factor 100) or BTC (factor 1,000,000).
        // For now parse at factor 100 (USDT); ETHBTC uses BTC which is refined
        // in Phase 5.6 when the LegRiskStateMachine provides symbol context.
        result.cumulativeQuoteQuantityTicks =
            decimalStringToLots(quoteQtyStr, 100LL);
    }

    // Average fill price = cumulativeQuoteQty / executedQty.
    // Use __int128 for the intermediate product to prevent overflow, and
    // guard against executedQuantityLots == 0 (no division by zero).
    if (result.executedQuantityLots > 0 && result.cumulativeQuoteQuantityTicks > 0)
    {
        const int64_t quantityFactor =
            (request.symbolId == SymbolId::BtcUsdt)
                ? kQuantityFactor_BtcUsdt
                : kQuantityFactor_EthUsdt;

        result.avgFillPriceTicks = static_cast<int64_t>(
            (static_cast<__int128>(result.cumulativeQuoteQuantityTicks) *
             quantityFactor) /
            result.executedQuantityLots
        );
    }

    return result;
}

// ---------------------------------------------------------------------------
// cancelOrder
// ---------------------------------------------------------------------------

bool BinanceOrderRestClient::cancelOrder(
    SymbolId symbolId,
    uint64_t exchangeOrderId) noexcept
{
    const std::string_view symbolName = symbolIdToString(symbolId);
    if (symbolName.empty()) return false;

    std::string queryParams;
    queryParams.reserve(128u);
    queryParams += "symbol=";
    queryParams += symbolName;
    {
        char orderIdBuffer[24];
        std::snprintf(orderIdBuffer, sizeof(orderIdBuffer), "%llu",
                      static_cast<unsigned long long>(exchangeOrderId));
        queryParams += "&orderId=";
        queryParams += orderIdBuffer;
    }

    if (!authenticator_.signQueryString(queryParams))
        return false;

    const std::string pathWithQuery =
        std::string{ kOrderPath } + "?" + queryParams;

    const std::string responseBody =
        sendRequest("DELETE", pathWithQuery, "");

    const std::string status = extractJsonString(responseBody, "status");
    return (status == "CANCELED" || status == "CANCELLED");
}

// ---------------------------------------------------------------------------
// cancelAllOrders
// ---------------------------------------------------------------------------

uint32_t BinanceOrderRestClient::cancelAllOrders(SymbolId symbolId) noexcept
{
    const std::string_view symbolName = symbolIdToString(symbolId);
    if (symbolName.empty()) return 0u;

    std::string queryParams;
    queryParams += "symbol=";
    queryParams += symbolName;

    if (!authenticator_.signQueryString(queryParams))
        return 0u;

    const std::string pathWithQuery =
        std::string{ kOpenOrdersPath } + "?" + queryParams;

    const std::string responseBody =
        sendRequest("DELETE", pathWithQuery, "");

    return parseOpenOrdersCancelCount(responseBody);
}

}  // namespace arbitrage::broker
