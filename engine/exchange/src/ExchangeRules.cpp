#include "exchange/inc/ExchangeRules.hpp"

#include <simdjson.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace arbitrage::exchange {

namespace {

// ---------------------------------------------------------------------------
// Small JSON accessors over simdjson::dom — error codes only, no exceptions.
// ---------------------------------------------------------------------------

[[nodiscard]] bool getString(const simdjson::dom::object& object,
                             const char*                  key,
                             std::string_view&            out) noexcept
{
    simdjson::dom::element element;
    if (object.at_key(key).get(element) != simdjson::SUCCESS)
        return false;
    return element.get(out) == simdjson::SUCCESS;
}

[[nodiscard]] bool getBool(const simdjson::dom::object& object,
                           const char*                  key,
                           bool&                        out) noexcept
{
    simdjson::dom::element element;
    if (object.at_key(key).get(element) != simdjson::SUCCESS)
        return false;
    return element.get(out) == simdjson::SUCCESS;
}

[[nodiscard]] bool getInt(const simdjson::dom::object& object,
                          const char*                  key,
                          int64_t&                     out) noexcept
{
    simdjson::dom::element element;
    if (object.at_key(key).get(element) != simdjson::SUCCESS)
        return false;
    return element.get(out) == simdjson::SUCCESS;
}

[[nodiscard]] bool getExact(const simdjson::dom::object& object,
                            const char*                  key,
                            ExactDecimal&                out) noexcept
{
    std::string_view text;
    return getString(object, key, text) && parseExactDecimal(text, out);
}

[[nodiscard]] int symbolIndexFromName(std::string_view name) noexcept
{
    if (name == "BTCUSDT") return static_cast<int>(SymbolId::BtcUsdt);
    if (name == "ETHUSDT") return static_cast<int>(SymbolId::EthUsdt);
    if (name == "ETHBTC")  return static_cast<int>(SymbolId::EthBtc);
    return -1;
}

[[nodiscard]] const char* symbolName(std::size_t index) noexcept
{
    switch (index)
    {
        case 0:  return "BTCUSDT";
        case 1:  return "ETHUSDT";
        case 2:  return "ETHBTC";
        default: return "?";
    }
}

// ---------------------------------------------------------------------------
// FNV-1a over a canonical byte stream.
// ---------------------------------------------------------------------------

class Fingerprint
{
public:
    void addBytes(const void* data, std::size_t size) noexcept
    {
        const auto* bytes = static_cast<const unsigned char*>(data);
        for (std::size_t index = 0; index < size; ++index)
        {
            state_ ^= bytes[index];
            state_ *= 1099511628211ULL;
        }
    }
    void addInt(int64_t value) noexcept { addBytes(&value, sizeof(value)); }
    void addBool(bool value) noexcept   { addInt(value ? 1 : 0); }
    void addDecimal(const ExactDecimal& value) noexcept
    {
        addInt(value.unscaled);
        addInt(value.decimals);
    }
    void addText(std::string_view text) noexcept
    {
        addInt(static_cast<int64_t>(text.size()));
        addBytes(text.data(), text.size());
    }
    [[nodiscard]] uint64_t value() const noexcept { return state_; }

private:
    uint64_t state_{ 14695981039346656037ULL };
};

// Hash of everything that can change how we parse quotes or how the exchange
// validates our orders.  MARKET_LOT_SIZE.maxQty is excluded on purpose: it is a
// live liquidity figure that drifts continuously.
[[nodiscard]] uint64_t computeFingerprint(const ExchangeRules& rules) noexcept
{
    Fingerprint print;
    print.addText("exchange-rules-v1");

    for (std::size_t index = 0; index < rules.symbols.size(); ++index)
    {
        const SymbolRules& symbol = rules.symbols[index];
        print.addText(symbolName(index));
        print.addBool(symbol.present);
        print.addBool(symbol.tradable);
        print.addInt(symbol.baseAssetPrecision);
        print.addInt(symbol.quoteAssetPrecision);

        print.addDecimal(symbol.tickSize);
        print.addDecimal(symbol.minPrice);
        print.addDecimal(symbol.maxPrice);

        print.addDecimal(symbol.lotMinQty);
        print.addDecimal(symbol.lotMaxQty);
        print.addDecimal(symbol.lotStep);

        print.addBool(symbol.hasMarketLot);
        print.addDecimal(symbol.marketMinQty);
        print.addDecimal(symbol.marketStep);   // marketMaxQty intentionally omitted

        print.addBool(symbol.hasNotional);
        print.addDecimal(symbol.minNotional);
        print.addDecimal(symbol.maxNotional);
        print.addBool(symbol.applyMinNotionalToMarket);
        print.addBool(symbol.applyMaxNotionalToMarket);
        print.addInt(symbol.notionalAveragePriceMinutes);
    }
    return print.value();
}

[[nodiscard]] RulesStatus fail(RulesStatus status, std::string& detail, const char* text) noexcept
{
    detail = text;
    return status;
}

// Parses one symbol object into `rules`.
[[nodiscard]] RulesStatus parseSymbol(const simdjson::dom::object& object,
                                      SymbolRules&                  rules,
                                      std::string&                  detail)
{
    rules.present = true;

    std::string_view status;
    bool             spotAllowed = false;
    if (!getString(object, "status", status) || !getBool(object, "isSpotTradingAllowed", spotAllowed))
        return fail(RulesStatus::Malformed, detail, "symbol missing status/isSpotTradingAllowed");

    // MARKET must be an accepted order type: it is the only type the engine sends.
    bool marketAllowed = false;
    simdjson::dom::array orderTypes;
    if (object.at_key("orderTypes").get(orderTypes) == simdjson::SUCCESS)
    {
        for (simdjson::dom::element type : orderTypes)
        {
            std::string_view name;
            if (type.get(name) == simdjson::SUCCESS && name == "MARKET")
                marketAllowed = true;
        }
    }

    rules.tradable = (status == "TRADING") && spotAllowed && marketAllowed;

    int64_t precisionValue = 0;
    if (getInt(object, "baseAssetPrecision", precisionValue))
        rules.baseAssetPrecision = static_cast<int>(precisionValue);
    if (getInt(object, "quoteAssetPrecision", precisionValue))
        rules.quoteAssetPrecision = static_cast<int>(precisionValue);

    simdjson::dom::array filters;
    if (object.at_key("filters").get(filters) != simdjson::SUCCESS)
        return fail(RulesStatus::FilterMissing, detail, "symbol has no filters array");

    bool havePrice = false;
    bool haveLot   = false;

    for (simdjson::dom::element filterElement : filters)
    {
        simdjson::dom::object filter;
        if (filterElement.get(filter) != simdjson::SUCCESS)
            continue;

        std::string_view type;
        if (!getString(filter, "filterType", type))
            continue;

        if (type == "PRICE_FILTER")
        {
            if (!getExact(filter, "tickSize", rules.tickSize) ||
                !getExact(filter, "minPrice", rules.minPrice) ||
                !getExact(filter, "maxPrice", rules.maxPrice))
                return fail(RulesStatus::FilterMissing, detail, "PRICE_FILTER unparseable");
            havePrice = true;
        }
        else if (type == "LOT_SIZE")
        {
            if (!getExact(filter, "stepSize", rules.lotStep) ||
                !getExact(filter, "minQty", rules.lotMinQty) ||
                !getExact(filter, "maxQty", rules.lotMaxQty))
                return fail(RulesStatus::FilterMissing, detail, "LOT_SIZE unparseable");
            haveLot = true;
        }
        else if (type == "MARKET_LOT_SIZE")
        {
            if (!getExact(filter, "stepSize", rules.marketStep) ||
                !getExact(filter, "minQty", rules.marketMinQty) ||
                !getExact(filter, "maxQty", rules.marketMaxQty))
                return fail(RulesStatus::FilterMissing, detail, "MARKET_LOT_SIZE unparseable");
            rules.hasMarketLot = true;
        }
        else if (type == "NOTIONAL")
        {
            if (!getExact(filter, "minNotional", rules.minNotional) ||
                !getExact(filter, "maxNotional", rules.maxNotional) ||
                !getBool(filter, "applyMinToMarket", rules.applyMinNotionalToMarket) ||
                !getBool(filter, "applyMaxToMarket", rules.applyMaxNotionalToMarket))
                return fail(RulesStatus::FilterMissing, detail, "NOTIONAL unparseable");
            int64_t minutes = 0;
            if (getInt(filter, "avgPriceMins", minutes))
                rules.notionalAveragePriceMinutes = minutes;
            rules.hasNotional = true;
        }
        else if (type == "MIN_NOTIONAL" && !rules.hasNotional)
        {
            if (!getExact(filter, "minNotional", rules.minNotional) ||
                !getBool(filter, "applyToMarket", rules.applyMinNotionalToMarket))
                return fail(RulesStatus::FilterMissing, detail, "MIN_NOTIONAL unparseable");
            int64_t minutes = 0;
            if (getInt(filter, "avgPriceMins", minutes))
                rules.notionalAveragePriceMinutes = minutes;
            rules.hasNotional = true;
        }
    }

    if (!havePrice)
        return fail(RulesStatus::FilterMissing, detail, "PRICE_FILTER absent");
    if (!haveLot)
        return fail(RulesStatus::FilterMissing, detail, "LOT_SIZE absent");
    return RulesStatus::Ok;
}

// ---------------------------------------------------------------------------
// Scaling helpers
// ---------------------------------------------------------------------------

// value expressed at 10^decimals, rounding toward +inf (for minimums) or -inf (for maximums).
[[nodiscard]] bool scaleRounded(const ExactDecimal& value, int decimals, bool roundUp, int64_t& out) noexcept
{
    if (decimals < 0 || decimals > kMaxPowerOfTenExponent)
        return false;
    if (value.decimals <= decimals)
        return toScale(value, decimals, out);

    const int     drop    = value.decimals - decimals;
    const int64_t divisor = powerOfTen(drop);
    int64_t       result  = value.unscaled / divisor;
    if (roundUp && value.unscaled % divisor != 0)
        ++result;
    out = result;
    return true;
}

[[nodiscard]] int64_t greatestCommonDivisor(int64_t a, int64_t b) noexcept
{
    while (b != 0)
    {
        const int64_t remainder = a % b;
        a = b;
        b = remainder;
    }
    return a;
}

}  // namespace

// ---------------------------------------------------------------------------
// rulesStatusToString
// ---------------------------------------------------------------------------

const char* rulesStatusToString(RulesStatus status) noexcept
{
    switch (status)
    {
        case RulesStatus::Ok:            return "Ok";
        case RulesStatus::Malformed:     return "Malformed";
        case RulesStatus::SymbolMissing: return "SymbolMissing";
        case RulesStatus::FilterMissing: return "FilterMissing";
        case RulesStatus::NotTradable:   return "NotTradable";
        case RulesStatus::Unsupported:   return "Unsupported";
    }
    return "Unknown";
}

// ---------------------------------------------------------------------------
// parseExchangeInfo
// ---------------------------------------------------------------------------

RulesStatus parseExchangeInfo(std::string_view json, ExchangeRules& out, std::string& detail)
{
    out    = ExchangeRules{};
    detail.clear();

    if (json.empty())
        return fail(RulesStatus::Malformed, detail, "empty response");

    simdjson::dom::parser  parser;
    simdjson::dom::element document;
    if (parser.parse(json.data(), json.size()).get(document) != simdjson::SUCCESS)
        return fail(RulesStatus::Malformed, detail, "response is not valid JSON");

    simdjson::dom::object root;
    if (document.get(root) != simdjson::SUCCESS)
        return fail(RulesStatus::Malformed, detail, "response root is not an object");

    simdjson::dom::array symbols;
    if (root.at_key("symbols").get(symbols) != simdjson::SUCCESS)
        return fail(RulesStatus::Malformed, detail, "response has no symbols array (error body?)");

    RulesStatus firstFailure = RulesStatus::Ok;
    std::string firstDetail;

    for (simdjson::dom::element symbolElement : symbols)
    {
        simdjson::dom::object symbolObject;
        if (symbolElement.get(symbolObject) != simdjson::SUCCESS)
            continue;

        std::string_view name;
        if (!getString(symbolObject, "symbol", name))
            continue;

        const int index = symbolIndexFromName(name);
        if (index < 0)
            continue;   // a symbol we do not trade

        std::string symbolDetail;
        const RulesStatus status = parseSymbol(symbolObject, out.symbols[static_cast<std::size_t>(index)],
                                               symbolDetail);
        if (status != RulesStatus::Ok && firstFailure == RulesStatus::Ok)
        {
            firstFailure = status;
            firstDetail  = std::string{ name } + ": " + symbolDetail;
        }
    }

    // A fingerprint exists for any structurally valid response, so a symbol that
    // vanishes or a filter that disappears is itself a detectable change.
    out.fingerprint = computeFingerprint(out);

    if (firstFailure != RulesStatus::Ok)
    {
        detail = firstDetail;
        return firstFailure;
    }

    for (std::size_t index = 0; index < out.symbols.size(); ++index)
    {
        if (!out.symbols[index].present)
        {
            detail = std::string{ symbolName(index) } + " not present in response";
            return RulesStatus::SymbolMissing;
        }
        if (!out.symbols[index].tradable)
        {
            detail = std::string{ symbolName(index) } + " is not tradable (status/spot/MARKET)";
            return RulesStatus::NotTradable;
        }
    }
    return RulesStatus::Ok;
}

// ---------------------------------------------------------------------------
// deriveRules
// ---------------------------------------------------------------------------

RulesStatus deriveRules(const ExchangeRules& orderRules,
                        const ExchangeRules* dataRules,
                        DerivedRules&        out,
                        std::string&         detail)
{
    out    = DerivedRules{};
    detail.clear();

    const auto bothVenues = [&](auto&& accessor) {
        int decimals = accessor(orderRules);
        if (dataRules != nullptr)
            decimals = std::max(decimals, accessor(*dataRules));
        return decimals;
    };

    // Number of decimals a venue's tick/step needs, never below the legacy scale.
    const auto tickDecimals = [&](SymbolId symbol, int legacyDecimals) {
        return std::max(legacyDecimals, bothVenues([symbol](const ExchangeRules& rules) {
            return rules.forSymbol(symbol).tickSize.decimals;
        }));
    };
    const auto stepDecimals = [&](SymbolId symbol, int legacyDecimals) {
        return std::max(legacyDecimals, bothVenues([symbol](const ExchangeRules& rules) {
            const SymbolRules& entry = rules.forSymbol(symbol);
            int decimals = entry.lotStep.decimals;
            if (entry.hasMarketLot && entry.marketStep.unscaled != 0)
                decimals = std::max(decimals, entry.marketStep.decimals);
            return decimals;
        }));
    };

    const int usdtDecimals = std::max(tickDecimals(SymbolId::BtcUsdt, 2), tickDecimals(SymbolId::EthUsdt, 2));
    const int ethBtcPriceDecimals = tickDecimals(SymbolId::EthBtc, 6);
    const int ethLotDecimals = std::max(stepDecimals(SymbolId::EthUsdt, 4), stepDecimals(SymbolId::EthBtc, 4));
    const int btcLotDecimals = stepDecimals(SymbolId::BtcUsdt, 5);

    for (const int decimals : { usdtDecimals, ethBtcPriceDecimals, ethLotDecimals, btcLotDecimals })
    {
        if (decimals > kMaxScaleDecimals)
            return fail(RulesStatus::Unsupported, detail, "exchange precision exceeds 8 decimals");
    }

    out.table.usdt        = powerOfTen(usdtDecimals);
    out.table.ethBtcPrice = powerOfTen(ethBtcPriceDecimals);
    out.table.ethLot      = powerOfTen(ethLotDecimals);
    out.table.btcLot      = powerOfTen(btcLotDecimals);

    // Sanity: the largest price/quantity the exchange allows must be representable
    // with headroom, otherwise products in the strategy and book math could overflow.
    constexpr int64_t kHeadroomLimit = 1'000'000'000'000'000LL;   // 1e15
    for (std::size_t index = 0; index < out.limits.size(); ++index)
    {
        const SymbolId symbol = static_cast<SymbolId>(index);
        const SymbolRules& rules = orderRules.forSymbol(symbol);
        const int64_t priceFactor    = out.table.priceFactor(symbol);
        const int64_t quantityFactor = out.table.quantityFactor(symbol);

        int64_t maxPriceTicks = 0;
        int64_t maxQuantityLots = 0;
        if (!scaleRounded(rules.maxPrice, decimalPlacesOfFactor(priceFactor), false, maxPriceTicks) ||
            !scaleRounded(rules.lotMaxQty, decimalPlacesOfFactor(quantityFactor), false, maxQuantityLots) ||
            maxPriceTicks > kHeadroomLimit || maxQuantityLots > kHeadroomLimit)
            return fail(RulesStatus::Unsupported, detail,
                        "maximum price/quantity not representable with overflow headroom");

        OrderLimits& limits = out.limits[index];
        const int priceDecimals    = decimalPlacesOfFactor(priceFactor);
        const int quantityDecimals = decimalPlacesOfFactor(quantityFactor);

        // Step: LOT_SIZE.stepSize, and MARKET_LOT_SIZE.stepSize when it is enabled.
        int64_t stepLots = 0;
        if (!scaleRounded(rules.lotStep, quantityDecimals, true, stepLots) || stepLots < 1)
            return fail(RulesStatus::Unsupported, detail, "LOT_SIZE stepSize not representable");

        if (rules.hasMarketLot && rules.marketStep.unscaled != 0)
        {
            int64_t marketStepLots = 0;
            if (!scaleRounded(rules.marketStep, quantityDecimals, true, marketStepLots) || marketStepLots < 1)
                return fail(RulesStatus::Unsupported, detail, "MARKET_LOT_SIZE stepSize not representable");
            const int64_t divisor = greatestCommonDivisor(stepLots, marketStepLots);
            int64_t       combined = 0;
            if (__builtin_mul_overflow(stepLots / divisor, marketStepLots, &combined))
                return fail(RulesStatus::Unsupported, detail, "combined lot step overflows");
            stepLots = combined;   // a quantity valid for both filters is a multiple of the lcm
        }
        limits.stepLots = stepLots;

        // Minimum: the larger of the two filters, and at least one step.
        int64_t minQuantity = 0;
        if (!scaleRounded(rules.lotMinQty, quantityDecimals, true, minQuantity))
            return fail(RulesStatus::Unsupported, detail, "LOT_SIZE minQty not representable");
        if (rules.hasMarketLot)
        {
            int64_t marketMin = 0;
            if (!scaleRounded(rules.marketMinQty, quantityDecimals, true, marketMin))
                return fail(RulesStatus::Unsupported, detail, "MARKET_LOT_SIZE minQty not representable");
            minQuantity = std::max(minQuantity, marketMin);
        }
        // Round the minimum up to a whole number of steps so it is itself a valid quantity.
        minQuantity = std::max<int64_t>(minQuantity, stepLots);
        const int64_t remainder = minQuantity % stepLots;
        if (remainder != 0)
            minQuantity += stepLots - remainder;
        limits.minQuantityLots = minQuantity;

        // Maximum: the smaller of the two filters (a disabled market max of 0 is ignored).
        int64_t maxQuantity = maxQuantityLots;
        if (rules.hasMarketLot && rules.marketMaxQty.unscaled > 0)
        {
            int64_t marketMax = 0;
            if (scaleRounded(rules.marketMaxQty, quantityDecimals, false, marketMax))
                maxQuantity = std::min(maxQuantity, marketMax);
        }
        limits.maxQuantityLots = maxQuantity;

        // Notional, in the symbol's price scale (USDT ticks, or BTC at the ETHBTC tick scale).
        if (rules.hasNotional)
        {
            int64_t minNotional = 0;
            int64_t maxNotional = 0;
            if (!scaleRounded(rules.minNotional, priceDecimals, true, minNotional) ||
                !scaleRounded(rules.maxNotional, priceDecimals, false, maxNotional))
                return fail(RulesStatus::Unsupported, detail, "notional not representable");
            limits.minNotionalQuote   = minNotional;
            limits.maxNotionalQuote   = (rules.maxNotional.unscaled > 0) ? maxNotional : INT64_MAX;
            limits.enforceMinNotional = rules.applyMinNotionalToMarket && minNotional > 0;
            limits.enforceMaxNotional = rules.applyMaxNotionalToMarket && rules.maxNotional.unscaled > 0;
        }

        if (limits.minQuantityLots > limits.maxQuantityLots)
            return fail(RulesStatus::Unsupported, detail, "minimum quantity exceeds maximum");

        limits.valid = true;
    }

    return RulesStatus::Ok;
}

}  // namespace arbitrage::exchange
