#include "broker/inc/BinanceOrderRestClient.hpp"
#include "network/inc/TlsConnection.hpp"

#include "exchange/inc/BinanceTypes.hpp"
#include "broker/inc/OrderWireFormat.hpp"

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
    if (formatOrderQuantity(request.symbolId, request.quantityLots,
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

    // An error body ({"code":-1013,"msg":"Filter failure: LOT_SIZE"}) means the
    // exchange refused the order.  A filter failure means our model of its
    // trading rules is wrong; the rules guard decides what to do about that.
    {
        bool isFilterFailure = false;
        if (parseExchangeError(responseBody, result.exchangeErrorCode, isFilterFailure) &&
            isFilterFailure)
            result.flags |= kResultFilterRejection;
    }

    applyFilledAmounts(request.symbolId, request.side,
                       extractJsonString(responseBody, "executedQty"),
                       extractJsonString(responseBody, "cummulativeQuoteQty"),
                       result);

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
