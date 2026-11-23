#pragma once

// BinanceRulesVenue.hpp — builds a RulesVenue that fetches exchangeInfo for the three
// symbols the engine trades over HTTPS, with a bounded socket timeout.

#include "exchange/inc/ExchangeRulesGuard.hpp"

#include <string>

namespace arbitrage::exchange {

// `host` e.g. "api.binance.com" or "testnet.binance.vision".
// The returned fetch yields the response body on HTTP 200 and an empty string on any
// failure (network error, non-200, rate limit), which the guard treats as "not verified".
[[nodiscard]] RulesVenue makeBinanceRulesVenue(std::string name, std::string host, int timeoutMs = 5'000);

}  // namespace arbitrage::exchange
