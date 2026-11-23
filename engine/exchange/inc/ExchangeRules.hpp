#pragma once

// ExchangeRules.hpp — the exchange's trading rules for our three symbols, parsed
// exactly, fingerprinted, and turned into the engine's precision table and order
// limits.
//
// Pipeline (all cold path, startup and refresh only):
//
//   exchangeInfo JSON ──parseExchangeInfo──▶ ExchangeRules   (exact decimals, scale-free)
//   ExchangeRules     ──deriveRules───────▶ DerivedRules     (PrecisionTable + OrderLimits)
//
// Fail-closed throughout: a missing symbol, missing required filter, non-tradable
// symbol or unrepresentable value is an error, never a default.
//
// The fingerprint covers every field that could change how we parse prices or how
// the exchange validates our orders.  It deliberately EXCLUDES serverTime and
// MARKET_LOT_SIZE.maxQty: measured over ~15 hours of real responses those were the
// only fields that drifted, and maxQty moves continuously with liquidity.  Any other
// difference is a genuine rule change.

#include "exchange/inc/BinanceTypes.hpp"
#include "exchange/inc/DecimalString.hpp"
#include "exchange/inc/PrecisionTable.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace arbitrage::exchange {

enum class RulesStatus : uint8_t
{
    Ok,
    Malformed,       // not JSON, or required structure absent
    SymbolMissing,   // one of our three symbols is not in the response
    FilterMissing,   // PRICE_FILTER or LOT_SIZE absent / unparseable for a symbol
    NotTradable,     // status != TRADING, spot trading off, or MARKET orders not allowed
    Unsupported,     // parses, but cannot be represented by the engine
};

[[nodiscard]] const char* rulesStatusToString(RulesStatus status) noexcept;

// ---------------------------------------------------------------------------
// Exact per-symbol rules as published by the exchange (no scale applied).
// ---------------------------------------------------------------------------
struct SymbolRules
{
    bool present{ false };
    bool tradable{ false };

    int baseAssetPrecision{ 0 };
    int quoteAssetPrecision{ 0 };

    ExactDecimal tickSize{};
    ExactDecimal minPrice{};
    ExactDecimal maxPrice{};

    ExactDecimal lotMinQty{};
    ExactDecimal lotMaxQty{};
    ExactDecimal lotStep{};

    bool         hasMarketLot{ false };
    ExactDecimal marketMinQty{};
    ExactDecimal marketMaxQty{};      // dynamic: used for validation, never fingerprinted
    ExactDecimal marketStep{};        // unscaled == 0 means "no extra step"

    bool         hasNotional{ false };
    ExactDecimal minNotional{};
    ExactDecimal maxNotional{};
    bool         applyMinNotionalToMarket{ false };
    bool         applyMaxNotionalToMarket{ false };
    int64_t      notionalAveragePriceMinutes{ 0 };   // exchange prices MARKET notionals off this average
};

struct ExchangeRules
{
    std::array<SymbolRules, 3> symbols{};
    uint64_t                   fingerprint{ 0 };

    [[nodiscard]] const SymbolRules& forSymbol(SymbolId symbol) const noexcept
    {
        return symbols[static_cast<std::size_t>(symbol)];
    }
};

// Parses a GET /api/v3/exchangeInfo?symbols=[...] response.  `out.fingerprint` is
// filled whenever the body is valid JSON, even if a symbol is missing, so a
// removed symbol is detectable as a change.  `detail` explains any failure.
[[nodiscard]] RulesStatus parseExchangeInfo(
    std::string_view json,
    ExchangeRules&   out,
    std::string&     detail);

// ---------------------------------------------------------------------------
// Per-symbol order limits expressed in the engine's scales.
// ---------------------------------------------------------------------------
struct OrderLimits
{
    bool    valid{ false };

    int64_t stepLots{ 1 };                 // orders must be a multiple of this
    int64_t minQuantityLots{ 1 };
    int64_t maxQuantityLots{ INT64_MAX };

    // Notional bounds, in the symbol's PRICE scale (quantity × price / quantityFactor
    // is naturally in that unit): USDT ticks for the USDT pairs, BTC at the ETHBTC tick
    // scale for ETHBTC.
    int64_t minNotionalQuote{ 0 };
    int64_t maxNotionalQuote{ INT64_MAX };
    bool    enforceMinNotional{ false };
    bool    enforceMaxNotional{ false };
};

struct DerivedRules
{
    PrecisionTable                   table{};
    std::array<OrderLimits, 3>       limits{};

    [[nodiscard]] const OrderLimits& limitsFor(SymbolId symbol) const noexcept
    {
        return limits[static_cast<std::size_t>(symbol)];
    }
};

// Derives the precision table and order limits.
//   orderRules  the venue we place orders on (increments, notionals).
//   dataRules   optional second venue whose quotes we parse (e.g. mainnet market
//               data while trading on testnet).  Scales cover BOTH venues so no
//               quote from either is ever truncated.
[[nodiscard]] RulesStatus deriveRules(
    const ExchangeRules& orderRules,
    const ExchangeRules* dataRules,
    DerivedRules&        out,
    std::string&         detail);

}  // namespace arbitrage::exchange
