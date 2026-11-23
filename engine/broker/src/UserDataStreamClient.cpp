#include "broker/inc/UserDataStreamClient.hpp"
#include "broker/inc/OrderWireFormat.hpp"
#include "network/inc/TlsConnection.hpp"
#include "network/inc/WebSocketClient.hpp"

#include <cstdio>
#include <cstring>
#include <string>

namespace arbitrage::broker {

using namespace arbitrage::network;

// ---------------------------------------------------------------------------
// File-local helpers
// ---------------------------------------------------------------------------

namespace {

constexpr std::string_view kStreamHost       = "stream.binance.com";
constexpr std::string_view kStreamHostHeader = "stream.binance.com:9443";
constexpr std::string_view kTestnetStreamHost       = "testnet.binance.vision";
constexpr std::string_view kTestnetStreamHostHeader = "testnet.binance.vision";

// Parse the `e` event type field from a UDS message.
std::string_view extractEventType(const char* json, std::size_t length) noexcept
{
    const std::string_view sv{ json, length };
    const auto pos = sv.find("\"e\":\"");
    if (pos == std::string_view::npos) return {};
    const auto start = pos + 5u;
    const auto end   = sv.find('"', start);
    return (end == std::string_view::npos) ? std::string_view{} :
           sv.substr(start, end - start);
}

// Parse a quoted string field from a JSON object.
std::string extractField(const char* json, std::size_t length, const char* field) noexcept
{
    const std::string_view sv{ json, length };
    std::string search = "\"";
    search += field;
    search += "\":\"";
    const auto pos = sv.find(search);
    if (pos == std::string_view::npos) return {};
    const auto start = pos + search.size();
    const auto end   = sv.find('"', start);
    return (end == std::string_view::npos) ? std::string{} :
           std::string{ sv.substr(start, end - start) };
}

// Parse a numeric field from a JSON object: "field":NNN
uint64_t extractNumericField(const char* json, std::size_t length, const char* field) noexcept
{
    const std::string_view sv{ json, length };
    std::string search = "\"";
    search += field;
    search += "\":";
    const auto pos = sv.find(search);
    if (pos == std::string_view::npos) return 0u;
    uint64_t value = 0u;
    std::sscanf(sv.data() + pos + search.size(), "%llu",
                reinterpret_cast<unsigned long long*>(&value));
    return value;
}

// Map Binance executionReport "X" status to OrderStatus.
OrderStatus parseUdsOrderStatus(const std::string& status) noexcept
{
    if (status == "NEW")               return OrderStatus::New;
    if (status == "PARTIALLY_FILLED")  return OrderStatus::PartiallyFilled;
    if (status == "FILLED")            return OrderStatus::Filled;
    if (status == "CANCELED")          return OrderStatus::Cancelled;
    if (status == "REJECTED")          return OrderStatus::Rejected;
    if (status == "EXPIRED")           return OrderStatus::Expired;
    return OrderStatus::LocalError;
}

// Map an executionReport symbol ("s") to the engine's SymbolId.
bool parseUdsSymbol(const std::string& symbol, arbitrage::exchange::SymbolId& out) noexcept
{
    using arbitrage::exchange::SymbolId;
    if (symbol == "BTCUSDT") { out = SymbolId::BtcUsdt; return true; }
    if (symbol == "ETHUSDT") { out = SymbolId::EthUsdt; return true; }
    if (symbol == "ETHBTC")  { out = SymbolId::EthBtc;  return true; }
    return false;
}

}  // namespace

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

UserDataStreamClient::UserDataStreamClient(
    const ListenKeyManager& keyManager,
    bool                    useTestnet,
    FillCallback            onFill)
    : keyManager_{ keyManager }
    , useTestnet_{ useTestnet }
    , onFill_{ std::move(onFill) }
{}

UserDataStreamClient::~UserDataStreamClient() noexcept
{
    stop();
}

// ---------------------------------------------------------------------------
// start / stop
// ---------------------------------------------------------------------------

void UserDataStreamClient::start(int /* coreIndex */) noexcept
{
    shouldStop_.store(false, std::memory_order_relaxed);
    thread_ = std::thread([this]() noexcept { readLoop(); });
}

void UserDataStreamClient::stop() noexcept
{
    if (!thread_.joinable()) return;
    shouldStop_.store(true, std::memory_order_release);
    thread_.join();
    connected_.store(false, std::memory_order_relaxed);
}

bool     UserDataStreamClient::isConnected()       const noexcept { return connected_.load(std::memory_order_relaxed); }
uint64_t UserDataStreamClient::totalFillsReceived() const noexcept { return totalFillsReceived_.load(std::memory_order_relaxed); }

// ---------------------------------------------------------------------------
// readLoop
// ---------------------------------------------------------------------------

void UserDataStreamClient::readLoop() noexcept
{
    constexpr std::size_t kReceiveBufferSize = 16'384u;

    while (!shouldStop_.load(std::memory_order_relaxed))
    {
        const std::string& key = keyManager_.listenKey();
        if (key.empty())
        {
            std::this_thread::sleep_for(std::chrono::seconds{ 2 });
            continue;
        }

        const std::string_view host       = useTestnet_ ? kTestnetStreamHost       : kStreamHost;
        const std::string_view hostHeader = useTestnet_ ? kTestnetStreamHostHeader : kStreamHostHeader;
        const std::string path = "/ws/" + key;

        TlsConnection tlsConnection;
        tlsConnection.setTimeout(10'000);
        if (tlsConnection.connect(host, "9443") != TlsResult::Success)
        {
            std::this_thread::sleep_for(std::chrono::seconds{ 5 });
            continue;
        }

        WebSocketClient wsClient;
        if (wsClient.connect(tlsConnection, hostHeader, path) != WebSocketResult::Success)
        {
            std::this_thread::sleep_for(std::chrono::seconds{ 5 });
            continue;
        }

        connected_.store(true, std::memory_order_release);
        std::printf("[UserDataStream] Connected\n");

        std::string messageBuffer;
        messageBuffer.resize(kReceiveBufferSize);

        while (!shouldStop_.load(std::memory_order_relaxed))
        {
            const int bytesRead = wsClient.readNextTextFrame(
                reinterpret_cast<uint8_t*>(messageBuffer.data()),
                kReceiveBufferSize - 1u);

            if (bytesRead == 0)
                break;  // CLOSE frame — reconnect
            if (bytesRead < 0)
                break;  // error — reconnect

            processMessage(messageBuffer.data(), static_cast<std::size_t>(bytesRead));
        }

        connected_.store(false, std::memory_order_release);
        if (!shouldStop_.load(std::memory_order_relaxed))
            std::this_thread::sleep_for(std::chrono::seconds{ 2 });
    }
}

// ---------------------------------------------------------------------------
// processMessage
// ---------------------------------------------------------------------------

void UserDataStreamClient::processMessage(
    const char* messageData, std::size_t messageLength) noexcept
{
    const std::string_view eventType = extractEventType(messageData, messageLength);
    if (eventType != "executionReport")
        return;

    ++totalFillsReceived_;

    if (onFill_ == nullptr)
        return;

    // Build an OrderResult from the executionReport fields.
    OrderResult result;
    result.status              = parseUdsOrderStatus(extractField(messageData, messageLength, "X"));
    result.exchangeOrderId     = extractNumericField(messageData, messageLength, "i");
    result.transactionTimestampMs = extractNumericField(messageData, messageLength, "T");

    // c = clientOrderId (string UUID)
    const std::string clientIdStr = extractField(messageData, messageLength, "c");
    if (!clientIdStr.empty())
    {
        // clientOrderId was stored as an rdtsc uint64_t converted to string.
        std::sscanf(clientIdStr.c_str(), "%llu",
                    reinterpret_cast<unsigned long long*>(&result.clientOrderId));
    }

    // z = cumulative filled quantity (base asset string)
    // Z = cumulative quote quantity (quote asset string)
    // Both are scaled by the symbol's precision-table entries, never a fixed factor.
    arbitrage::exchange::SymbolId reportSymbol{};
    if (!parseUdsSymbol(extractField(messageData, messageLength, "s"), reportSymbol))
        return;   // not one of our three symbols

    const OrderSide reportSide =
        (extractField(messageData, messageLength, "S") == "SELL") ? OrderSide::Sell : OrderSide::Buy;

    applyFilledAmounts(reportSymbol, reportSide,
                       extractField(messageData, messageLength, "z"),
                       extractField(messageData, messageLength, "Z"),
                       result);

    onFill_(result);
}

}  // namespace arbitrage::broker
