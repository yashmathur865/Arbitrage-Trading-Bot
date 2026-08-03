#pragma once

// BinanceOrderRestClient.hpp — signs and sends order requests to Binance REST API.
//
// The ONLY component in the engine that makes outbound HTTP calls for order
// execution.  Uses TlsConnection directly (same as HttpRestClient internally)
// to send POST for order submission and DELETE for cancellations.
//
// Endpoint routing:
//   Testnet:    testnet.binance.vision:443
//   Production: api.binance.com:443
//
// Response parsing uses strstr-based extraction — no simdjson dependency.
// Order responses are small (<2 KB), fixed-format JSON.
//
// Implementation in BinanceOrderRestClient.cpp.

#include "broker/inc/BinanceAuthenticator.hpp"
#include "broker/inc/OrderTypes.hpp"

namespace arbitrage::broker {

// ---------------------------------------------------------------------------
class BinanceOrderRestClient
{
public:
    BinanceOrderRestClient(const BinanceAuthenticator& authenticator,
                           bool                         useTestnet,
                           int                          restTimeoutMs = 0);

    // Returns true when connected to mainnet (useTestnet == false).
    [[nodiscard]] bool isMainnet() const noexcept { return !useTestnet_; }
    // Blocks until the exchange responds (typically 20–200 ms over internet).
    // Returns status == LocalError on any network or signing failure.
    [[nodiscard]] OrderResult submitMarketOrder(
        const OrderRequest& request) noexcept;

    // DELETE /api/v3/order — cancel one specific order by exchange order ID.
    // Returns true if the cancel was acknowledged by the exchange.
    [[nodiscard]] bool cancelOrder(
        arbitrage::exchange::SymbolId symbolId,
        uint64_t                      exchangeOrderId) noexcept;

    // DELETE /api/v3/openOrders — cancel ALL open orders for one symbol.
    // Returns the number of orders cancelled (0 if none were open).
    // Used by KillSwitch::executeEmergencyCancelAll().
    [[nodiscard]] uint32_t cancelAllOrders(
        arbitrage::exchange::SymbolId symbolId) noexcept;

private:
    const BinanceAuthenticator& authenticator_;
    bool                        useTestnet_;
    int                         restTimeoutMs_{ 0 };

    // Build and send one HTTP request, return the raw response body.
    // method: "POST", "DELETE", "GET"
    // pathWithQuery: already URL-encoded path + query string
    // body: POST body (empty for GET/DELETE)
    [[nodiscard]] std::string sendRequest(const std::string& method,
                                           const std::string& pathWithQuery,
                                           const std::string& body) const noexcept;
};

}  // namespace arbitrage::broker
