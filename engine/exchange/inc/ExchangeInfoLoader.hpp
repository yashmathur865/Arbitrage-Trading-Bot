#pragma once

// ExchangeInfoLoader.hpp — fetches tick/step/minNotional filters for each trading
// symbol from Binance GET /api/v3/exchangeInfo at engine startup.
//
// The response is public (no authentication required).  Values are compared against
// the compile-time constants in BinanceTypes.hpp at startup; a mismatch is logged as
// a warning and the dynamic values take precedence for order validation.
//
// Called once from LiveBroker::start() before the OrderIoThread begins.
// Results are passed to OrderIoThread::setExchangeInfo() for use by the
// order quantity validator (6.6).
//
// Implementation in ExchangeInfoLoader.cpp.

#include "exchange/inc/BinanceTypes.hpp"

#include <cstdint>

namespace arbitrage::network { class HttpRestClient; }

namespace arbitrage::exchange {

// ---------------------------------------------------------------------------
// Per-symbol exchange filter values.
// ---------------------------------------------------------------------------
struct SymbolFilters
{
    int64_t  priceFactor{ 0 };         // 1 / tickSize expressed as integer multiplier
    int64_t  quantityFactor{ 0 };      // 1 / stepSize expressed as integer multiplier
    int64_t  minQuantityLots{ 0 };     // minimum order quantity in lots
    int64_t  minNotionalTicks{ 0 };    // minimum order notional in USDT ticks
    bool     loaded{ false };
};

// ---------------------------------------------------------------------------
struct ExchangeInfo
{
    SymbolFilters btcUsdt;
    SymbolFilters ethUsdt;
    SymbolFilters ethBtc;

    // Returns filters for the given symbol.  Returns a default-zero struct if
    // the symbolId has no loaded filters.
    [[nodiscard]] const SymbolFilters& filtersFor(SymbolId symbolId) const noexcept;

    // True when all three symbols have been loaded successfully.
    [[nodiscard]] bool isFullyLoaded() const noexcept;
};

// ---------------------------------------------------------------------------
class ExchangeInfoLoader
{
public:
    ExchangeInfoLoader(arbitrage::network::HttpRestClient& client,
                       bool                                useTestnet);

    // Fetches /api/v3/exchangeInfo for all three symbols.
    // Returns false on network/parse error (caller should abort startup or use defaults).
    // Falls back to the BinanceTypes.hpp compile-time constants on partial failure.
    [[nodiscard]] bool load() noexcept;

    [[nodiscard]] const ExchangeInfo& info() const noexcept;

private:
    arbitrage::network::HttpRestClient& client_;
    bool                                useTestnet_;
    ExchangeInfo                        info_{};

    // Load one symbol.  Returns false on failure.
    [[nodiscard]] bool loadSymbol(SymbolId symbolId) noexcept;
};

}  // namespace arbitrage::exchange
