#include "exchange/inc/BinanceRulesVenue.hpp"

#include "network/inc/HttpRestClient.hpp"

namespace arbitrage::exchange {

RulesVenue makeBinanceRulesVenue(std::string name, std::string host, int timeoutMs)
{
    RulesVenue venue;
    venue.name  = std::move(name);
    venue.fetch = [host = std::move(host), timeoutMs]() -> std::string {
        // symbols=["BTCUSDT","ETHUSDT","ETHBTC"] — one request for all three symbols.
        static constexpr std::string_view kPath =
            "/api/v3/exchangeInfo?symbols=%5B%22BTCUSDT%22,%22ETHUSDT%22,%22ETHBTC%22%5D";

        arbitrage::network::HttpRestClient client;
        client.setTimeoutMs(timeoutMs);
        const arbitrage::network::HttpResponse response = client.get(host, kPath);
        return response.statusCode == 200 ? response.body : std::string{};
    };
    return venue;
}

}  // namespace arbitrage::exchange
