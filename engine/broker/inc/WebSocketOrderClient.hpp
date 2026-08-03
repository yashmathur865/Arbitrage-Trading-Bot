#pragma once

// WebSocketOrderClient.hpp — persistent WebSocket connection for order submission.
//
// Uses the Binance WebSocket API (ws-api.binance.com/ws-api/v3) to submit
// and cancel orders over a persistent authenticated connection.
//
// Advantages over BinanceOrderRestClient:
//   • No per-order TLS handshake (~50-200 ms per REST order eliminated).
//   • Reuses the existing TCP+TLS connection for all orders in a session.
//   • Typical round-trip: ~1-5 ms vs ~50-200 ms for REST.
//
// Interface mirrors BinanceOrderRestClient — drop-in replacement in OrderIoThread.
// Falls back to the REST client when the WS connection is unavailable.
//
// Thread safety: single-caller (OrderIoThread) only.
//
// Implementation in WebSocketOrderClient.cpp.

#include "broker/inc/BinanceAuthenticator.hpp"
#include "broker/inc/OrderTypes.hpp"
#include "network/inc/TlsConnection.hpp"
#include "network/inc/WebSocketClient.hpp"

#include <cstdint>

namespace arbitrage::exchange { enum class SymbolId : uint8_t; }

namespace arbitrage::broker {

// ---------------------------------------------------------------------------
class WebSocketOrderClient
{
public:
    WebSocketOrderClient(const BinanceAuthenticator& authenticator,
                         bool                         useTestnet,
                         int                          timeoutMs = 5'000);

    // Establish the WebSocket connection.  Called once at OrderIoThread::start().
    // Returns false if the connection fails (caller should use REST fallback).
    [[nodiscard]] bool connect() noexcept;

    // Disconnect cleanly.
    void disconnect() noexcept;

    // Returns true when a WebSocket connection is active.
    [[nodiscard]] bool isConnected() const noexcept;

    // ---------------------------------------------------------------------------
    // Same interface as BinanceOrderRestClient — drop-in replacement.
    // ---------------------------------------------------------------------------

    // POST order.place — market order.  Blocks until exchange responds.
    // Returns status == LocalError on any network or signing failure.
    [[nodiscard]] OrderResult submitMarketOrder(const OrderRequest& request) noexcept;

    // order.cancel — cancel a specific order by exchange order ID.
    [[nodiscard]] bool cancelOrder(arbitrage::exchange::SymbolId symbolId,
                                   uint64_t                      exchangeOrderId) noexcept;

    // openOrders.cancelAll — cancel ALL open orders for one symbol.
    // Returns the number of orders cancelled.
    [[nodiscard]] uint32_t cancelAllOrders(
        arbitrage::exchange::SymbolId symbolId) noexcept;

private:
    const BinanceAuthenticator& authenticator_;
    bool                        useTestnet_;
    int                         timeoutMs_;
    bool                        connected_{ false };

    arbitrage::network::TlsConnection   tlsConnection_;
    arbitrage::network::WebSocketClient wsClient_;

    // Receive buffer for WS responses (responses are < 4 KB for market orders).
    static constexpr std::size_t kResponseBufferSize = 8'192u;
    char responseBuffer_[kResponseBufferSize]{};

    // Send a JSON request and read the response into responseBuffer_.
    // Returns number of bytes in responseBuffer_, or -1 on error.
    [[nodiscard]] int sendAndReceive(const std::string& requestJson) noexcept;

    // Attempt to reconnect after a connection loss.  Returns true if reconnected.
    [[nodiscard]] bool reconnect() noexcept;
};

}  // namespace arbitrage::broker
