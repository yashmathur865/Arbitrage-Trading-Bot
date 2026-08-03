#include "broker/inc/WebSocketOrderClient.hpp"
#include "exchange/inc/BinanceTypes.hpp"

#include <cstdio>
#include <cstring>
#include <string>

namespace arbitrage::broker {

using namespace arbitrage::exchange;
using namespace arbitrage::network;

// ---------------------------------------------------------------------------
// File-local constants and helpers
// ---------------------------------------------------------------------------

namespace {

constexpr std::string_view kMainnetHost       = "ws-api.binance.com";
constexpr std::string_view kMainnetHostHeader = "ws-api.binance.com:443";
constexpr std::string_view kTestnetHost       = "ws-api.testnet.binance.vision";
constexpr std::string_view kTestnetHostHeader = "ws-api.testnet.binance.vision:443";
constexpr std::string_view kWsApiPath         = "/ws-api/v3";

constexpr std::string_view symbolIdToName(SymbolId symbolId) noexcept
{
    switch (symbolId)
    {
        case SymbolId::BtcUsdt: return "BTCUSDT";
        case SymbolId::EthUsdt: return "ETHUSDT";
        case SymbolId::EthBtc:  return "ETHBTC";
        default:                return "";
    }
}

// Write quantity as decimal string with correct precision.
int quantityToString(SymbolId symbolId, int64_t quantityLots,
                     char* buf, std::size_t bufSize) noexcept
{
    switch (symbolId)
    {
        case SymbolId::BtcUsdt:
            return std::snprintf(buf, bufSize, "%.5f",
                static_cast<double>(quantityLots) / 100'000.0);
        case SymbolId::EthUsdt:
        case SymbolId::EthBtc:
            return std::snprintf(buf, bufSize, "%.4f",
                static_cast<double>(quantityLots) / 10'000.0);
        default:
            return 0;
    }
}

// Extract a quoted string field: "key":"value".
std::string extractStr(const char* json, std::size_t len, const char* key) noexcept
{
    std::string search = "\"";
    search += key;
    search += "\":\"";
    const char* pos = std::strstr(json, search.c_str());
    if (pos == nullptr) return {};
    const char* start = pos + search.size();
    const char* end   = std::strchr(start, '"');
    return (end == nullptr) ? std::string{} : std::string{ start, end };
}

// Extract a uint64_t field: "key":NNN.
uint64_t extractUint64(const char* json, const char* key) noexcept
{
    std::string search = "\"";
    search += key;
    search += "\":";
    const char* pos = std::strstr(json, search.c_str());
    if (pos == nullptr) return 0u;
    uint64_t value = 0u;
    std::sscanf(pos + search.size(), "%llu",
                reinterpret_cast<unsigned long long*>(&value));
    return value;
}

// Map Binance status string to OrderStatus enum.
OrderStatus parseOrderStatus(const std::string& s) noexcept
{
    if (s == "NEW")               return OrderStatus::New;
    if (s == "PARTIALLY_FILLED")  return OrderStatus::PartiallyFilled;
    if (s == "FILLED")            return OrderStatus::Filled;
    if (s == "CANCELED")          return OrderStatus::Cancelled;
    if (s == "REJECTED")          return OrderStatus::Rejected;
    if (s == "EXPIRED")           return OrderStatus::Expired;
    return OrderStatus::LocalError;
}

// Parse a decimal string to integer lots (same logic as BinanceOrderRestClient).
int64_t decimalToLots(const std::string& str, int64_t factor) noexcept
{
    if (str.empty()) return 0;
    const char* ptr = str.c_str();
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

// Count '{' characters after a "result":[ pattern — to count cancelled orders.
uint32_t countObjectsInResultArray(const char* json) noexcept
{
    const char* resultPos = std::strstr(json, "\"result\":[");
    if (resultPos == nullptr) return 0u;
    uint32_t count = 0u;
    for (const char* p = resultPos + 10; *p != '\0'; ++p)
        if (*p == '{') ++count;
    return count;
}

// Extract the HTTP status from the outer WS API response: "status":NNN.
int extractHttpStatus(const char* json) noexcept
{
    const char* pos = std::strstr(json, "\"status\":");
    if (pos == nullptr) return -1;
    int code = -1;
    std::sscanf(pos + 9, "%d", &code);
    return code;
}

}  // namespace

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

WebSocketOrderClient::WebSocketOrderClient(
    const BinanceAuthenticator& authenticator,
    bool                         useTestnet,
    int                          timeoutMs)
    : authenticator_{ authenticator }
    , useTestnet_{ useTestnet }
    , timeoutMs_{ timeoutMs }
{}

// ---------------------------------------------------------------------------
// connect / disconnect
// ---------------------------------------------------------------------------

bool WebSocketOrderClient::connect() noexcept
{
    disconnect();

    if (!authenticator_.isLoaded())
        return false;

    const std::string_view host       = useTestnet_ ? kTestnetHost       : kMainnetHost;
    const std::string_view hostHeader = useTestnet_ ? kTestnetHostHeader : kMainnetHostHeader;

    if (timeoutMs_ > 0)
        tlsConnection_.setTimeout(timeoutMs_);

    if (tlsConnection_.connect(host, "443") != TlsResult::Success)
    {
        std::fprintf(stderr, "[WsOrderClient] TLS connect failed to %.*s\n",
                     static_cast<int>(host.size()), host.data());
        return false;
    }

    if (wsClient_.connect(tlsConnection_, hostHeader, kWsApiPath) !=
        WebSocketResult::Success)
    {
        std::fprintf(stderr, "[WsOrderClient] WebSocket handshake failed\n");
        tlsConnection_.close();
        return false;
    }

    connected_ = true;
    std::printf("[WsOrderClient] Connected to %.*s\n",
                static_cast<int>(host.size()), host.data());
    return true;
}

void WebSocketOrderClient::disconnect() noexcept
{
    if (connected_)
    {
        wsClient_.close();
        tlsConnection_.close();
        connected_ = false;
    }
}

bool WebSocketOrderClient::isConnected() const noexcept
{
    return connected_;
}

bool WebSocketOrderClient::reconnect() noexcept
{
    disconnect();
    return connect();
}

// ---------------------------------------------------------------------------
// sendAndReceive
// ---------------------------------------------------------------------------

int WebSocketOrderClient::sendAndReceive(const std::string& requestJson) noexcept
{
    if (!connected_)
    {
        if (!reconnect())
            return -1;
    }

    if (wsClient_.sendTextFrame(requestJson) != WebSocketResult::Success)
    {
        connected_ = false;
        return -1;
    }

    const int bytesRead = wsClient_.readNextTextFrame(
        reinterpret_cast<uint8_t*>(responseBuffer_), kResponseBufferSize - 1u);

    if (bytesRead <= 0)
    {
        connected_ = false;
        return -1;
    }

    responseBuffer_[bytesRead] = '\0';
    return bytesRead;
}

// ---------------------------------------------------------------------------
// submitMarketOrder
// ---------------------------------------------------------------------------

OrderResult WebSocketOrderClient::submitMarketOrder(
    const OrderRequest& request) noexcept
{
    OrderResult result{};
    result.clientOrderId = request.clientOrderId;

    const std::string_view symbolName = symbolIdToName(request.symbolId);
    if (symbolName.empty() || !authenticator_.isLoaded())
        return result;

    char quantityBuf[32];
    if (quantityToString(request.symbolId, request.quantityLots,
                          quantityBuf, sizeof(quantityBuf)) <= 0)
        return result;

    char clientOrderIdBuf[24];
    std::snprintf(clientOrderIdBuf, sizeof(clientOrderIdBuf), "%llu",
                  static_cast<unsigned long long>(request.clientOrderId));

    // Build the params in query-string form for signing.
    std::string paramsQS;
    paramsQS.reserve(256u);
    paramsQS += "symbol=";
    paramsQS += symbolName;
    paramsQS += "&side=";
    paramsQS += (request.side == OrderSide::Buy) ? "BUY" : "SELL";
    paramsQS += "&type=MARKET&quantity=";
    paramsQS += quantityBuf;
    paramsQS += "&newClientOrderId=";
    paramsQS += clientOrderIdBuf;

    // signQueryString appends &timestamp=... &signature=...
    if (!authenticator_.signQueryString(paramsQS))
        return result;

    // Extract timestamp and signature substrings from the signed string.
    const auto sigAmpPos = paramsQS.rfind("&signature=");
    const auto tsAmpPos  = paramsQS.rfind("&timestamp=", sigAmpPos);
    const std::string timestampValue = paramsQS.substr(tsAmpPos + 11, sigAmpPos - tsAmpPos - 11);
    const std::string signatureValue = paramsQS.substr(sigAmpPos + 11);

    // Build the JSON request message.
    std::string requestJson;
    requestJson.reserve(512u);
    requestJson += "{\"id\":\"";
    requestJson += clientOrderIdBuf;
    requestJson += "\",\"method\":\"order.place\",\"params\":{";
    requestJson += "\"symbol\":\"";
    requestJson += symbolName;
    requestJson += "\",\"side\":\"";
    requestJson += (request.side == OrderSide::Buy) ? "BUY" : "SELL";
    requestJson += "\",\"type\":\"MARKET\",\"quantity\":\"";
    requestJson += quantityBuf;
    requestJson += "\",\"newClientOrderId\":\"";
    requestJson += clientOrderIdBuf;
    requestJson += "\",\"timestamp\":";
    requestJson += timestampValue;
    requestJson += ",\"apiKey\":\"";
    requestJson += authenticator_.apiKey();
    requestJson += "\",\"signature\":\"";
    requestJson += signatureValue;
    requestJson += "\"}}";

    const int responseBytes = sendAndReceive(requestJson);
    if (responseBytes <= 0)
        return result;

    // Check outer HTTP status.
    if (extractHttpStatus(responseBuffer_) != 200)
        return result;  // status == LocalError (default)

    // Parse the result object fields (same fields as REST response).
    result.exchangeOrderId        = extractUint64(responseBuffer_, "orderId");
    result.transactionTimestampMs = extractUint64(responseBuffer_, "transactTime");
    result.status                 = parseOrderStatus(
                                     extractStr(responseBuffer_, kResponseBufferSize, "status"));

    const std::string execQtyStr  = extractStr(responseBuffer_, kResponseBufferSize, "executedQty");
    const std::string quoteQtyStr = extractStr(responseBuffer_, kResponseBufferSize, "cummulativeQuoteQty");

    if (!execQtyStr.empty())
    {
        const int64_t qtyFactor =
            (request.symbolId == SymbolId::BtcUsdt) ? kQuantityFactor_BtcUsdt : kQuantityFactor_EthUsdt;
        result.executedQuantityLots = decimalToLots(execQtyStr, qtyFactor);
    }
    if (!quoteQtyStr.empty())
        result.cumulativeQuoteQuantityTicks = decimalToLots(quoteQtyStr, 100LL);

    // Compute avgFillPriceTicks (same __int128 logic as BinanceOrderRestClient).
    if (result.executedQuantityLots > 0 && result.cumulativeQuoteQuantityTicks > 0)
    {
        const int64_t qtyFactor =
            (request.symbolId == SymbolId::BtcUsdt) ? kQuantityFactor_BtcUsdt : kQuantityFactor_EthUsdt;
        result.avgFillPriceTicks = static_cast<int64_t>(
            (static_cast<__int128>(result.cumulativeQuoteQuantityTicks) * qtyFactor) /
            result.executedQuantityLots);
    }

    return result;
}

// ---------------------------------------------------------------------------
// cancelOrder
// ---------------------------------------------------------------------------

bool WebSocketOrderClient::cancelOrder(
    SymbolId symbolId, uint64_t exchangeOrderId) noexcept
{
    const std::string_view symbolName = symbolIdToName(symbolId);
    if (symbolName.empty() || !authenticator_.isLoaded())
        return false;

    char orderIdBuf[24];
    std::snprintf(orderIdBuf, sizeof(orderIdBuf), "%llu",
                  static_cast<unsigned long long>(exchangeOrderId));

    std::string paramsQS;
    paramsQS += "symbol=";
    paramsQS += symbolName;
    paramsQS += "&orderId=";
    paramsQS += orderIdBuf;

    if (!authenticator_.signQueryString(paramsQS)) return false;

    const auto sigAmpPos = paramsQS.rfind("&signature=");
    const auto tsAmpPos  = paramsQS.rfind("&timestamp=", sigAmpPos);
    const std::string ts  = paramsQS.substr(tsAmpPos + 11, sigAmpPos - tsAmpPos - 11);
    const std::string sig = paramsQS.substr(sigAmpPos + 11);

    char idBuf[24];
    std::snprintf(idBuf, sizeof(idBuf), "cancel%llu",
                  static_cast<unsigned long long>(exchangeOrderId));

    std::string req;
    req += "{\"id\":\""; req += idBuf;
    req += "\",\"method\":\"order.cancel\",\"params\":{";
    req += "\"symbol\":\""; req += symbolName;
    req += "\",\"orderId\":"; req += orderIdBuf;
    req += ",\"timestamp\":"; req += ts;
    req += ",\"apiKey\":\""; req += authenticator_.apiKey();
    req += "\",\"signature\":\""; req += sig;
    req += "\"}}";

    const int bytes = sendAndReceive(req);
    if (bytes <= 0) return false;

    const std::string status = extractStr(responseBuffer_, kResponseBufferSize, "status");
    return (status == "CANCELED" || status == "CANCELLED");
}

// ---------------------------------------------------------------------------
// cancelAllOrders
// ---------------------------------------------------------------------------

uint32_t WebSocketOrderClient::cancelAllOrders(SymbolId symbolId) noexcept
{
    const std::string_view symbolName = symbolIdToName(symbolId);
    if (symbolName.empty() || !authenticator_.isLoaded())
        return 0u;

    std::string paramsQS;
    paramsQS += "symbol=";
    paramsQS += symbolName;

    if (!authenticator_.signQueryString(paramsQS)) return 0u;

    const auto sigAmpPos = paramsQS.rfind("&signature=");
    const auto tsAmpPos  = paramsQS.rfind("&timestamp=", sigAmpPos);
    const std::string ts  = paramsQS.substr(tsAmpPos + 11, sigAmpPos - tsAmpPos - 11);
    const std::string sig = paramsQS.substr(sigAmpPos + 11);

    char idBuf[32];
    std::snprintf(idBuf, sizeof(idBuf), "cancelAll%.*s",
                  static_cast<int>(symbolName.size()), symbolName.data());

    std::string req;
    req += "{\"id\":\""; req += idBuf;
    req += "\",\"method\":\"openOrders.cancelAll\",\"params\":{";
    req += "\"symbol\":\""; req += symbolName;
    req += "\",\"timestamp\":"; req += ts;
    req += ",\"apiKey\":\""; req += authenticator_.apiKey();
    req += "\",\"signature\":\""; req += sig;
    req += "\"}}";

    const int bytes = sendAndReceive(req);
    if (bytes <= 0) return 0u;

    return countObjectsInResultArray(responseBuffer_);
}

}  // namespace arbitrage::broker
