#include "exchange/inc/ExchangeInfoLoader.hpp"
#include "exchange/inc/PrecisionTable.hpp"
#include "network/inc/HttpRestClient.hpp"

#include <cstdio>
#include <cstring>
#include <string>

namespace arbitrage::exchange {

using namespace arbitrage::network;

// ---------------------------------------------------------------------------
// File-local helpers
// ---------------------------------------------------------------------------

namespace {

// Parse a decimal filter value like "0.01000000" → integer multiplier.
// Returns how many decimal places the value has (e.g. "0.01" → factor 100).
// Uses the same fixed-point parser as decimalStringToLots in BinanceOrderRestClient.
int64_t decimalToFactor(const char* str) noexcept
{
    if (str == nullptr || *str == '\0') return 0;
    // Skip integer part.
    while (*str >= '0' && *str <= '9') ++str;
    if (*str != '.') return 1;
    ++str;
    int64_t factor = 1;
    while (*str >= '0' && *str <= '9')
    {
        factor *= 10;
        if (*str != '0') // keep going to count total digits
        {
            // After a non-zero digit, the factor is determined.
            // e.g. "0.01" → skip '0', see '1', factor = 100
        }
        ++str;
    }
    return factor;
}

// Parse "filterType":"LOT_SIZE" section from JSON and extract minQty/stepSize.
// Returns false if not found.
bool parseLotSizeFilter(const std::string& json,
                         std::size_t        searchFrom,
                         int64_t&           outMinQtyFactor,
                         int64_t&           outStepFactor) noexcept
{
    const auto pos = json.find("\"LOT_SIZE\"", searchFrom);
    if (pos == std::string::npos) return false;

    // Find stepSize field after the LOT_SIZE marker.
    const auto stepPos = json.find("\"stepSize\":\"", pos);
    if (stepPos == std::string::npos) return false;
    const auto stepStart = stepPos + 12u;
    const auto stepEnd   = json.find('"', stepStart);
    if (stepEnd == std::string::npos) return false;
    const std::string stepStr = json.substr(stepStart, stepEnd - stepStart);

    // Find minQty field.
    const auto minQtyPos = json.find("\"minQty\":\"", pos);
    if (minQtyPos == std::string::npos) return false;
    const auto minQtyStart = minQtyPos + 10u;
    const auto minQtyEnd   = json.find('"', minQtyStart);
    if (minQtyEnd == std::string::npos) return false;
    const std::string minQtyStr = json.substr(minQtyStart, minQtyEnd - minQtyStart);

    // stepFactor = 1/stepSize (e.g. "0.00001" → 100,000).
    outStepFactor  = decimalToFactor(stepStr.c_str());
    // minQty in lots = minQty_real × stepFactor.
    // Parse the value from the string.
    const char* p = minQtyStr.c_str();
    double minQtyReal = 0.0;
    std::sscanf(p, "%lf", &minQtyReal);
    outMinQtyFactor = static_cast<int64_t>(minQtyReal * static_cast<double>(outStepFactor) + 0.5);

    return (outStepFactor > 0);
}

// Parse "filterType":"PRICE_FILTER" to get tickSize factor.
bool parsePriceFilter(const std::string& json,
                       std::size_t        searchFrom,
                       int64_t&           outPriceFactor) noexcept
{
    const auto pos = json.find("\"PRICE_FILTER\"", searchFrom);
    if (pos == std::string::npos) return false;

    const auto tickPos = json.find("\"tickSize\":\"", pos);
    if (tickPos == std::string::npos) return false;
    const auto tickStart = tickPos + 12u;
    const auto tickEnd   = json.find('"', tickStart);
    if (tickEnd == std::string::npos) return false;
    const std::string tickStr = json.substr(tickStart, tickEnd - tickStart);

    outPriceFactor = decimalToFactor(tickStr.c_str());
    return (outPriceFactor > 0);
}

// Parse "filterType":"MIN_NOTIONAL" or "NOTIONAL" to get minNotional.
bool parseMinNotionalFilter(const std::string& json,
                             std::size_t        searchFrom,
                             int64_t            priceFactor,
                             int64_t&           outMinNotionalTicks) noexcept
{
    // Binance uses "MIN_NOTIONAL" for SPOT.
    auto pos = json.find("\"MIN_NOTIONAL\"", searchFrom);
    if (pos == std::string::npos)
        pos = json.find("\"NOTIONAL\"", searchFrom);  // newer API may rename
    if (pos == std::string::npos) return false;

    const auto notionalPos = json.find("\"minNotional\":\"", pos);
    if (notionalPos == std::string::npos) return false;
    const auto notionalStart = notionalPos + 15u;
    const auto notionalEnd   = json.find('"', notionalStart);
    if (notionalEnd == std::string::npos) return false;
    const std::string notionalStr = json.substr(notionalStart, notionalEnd - notionalStart);

    double minNotionalReal = 0.0;
    std::sscanf(notionalStr.c_str(), "%lf", &minNotionalReal);
    outMinNotionalTicks = static_cast<int64_t>(minNotionalReal * static_cast<double>(priceFactor) + 0.5);
    return true;
}

// Fallback: populate with compile-time constants from BinanceTypes.hpp.
SymbolFilters defaultFilters(SymbolId symbolId) noexcept
{
    SymbolFilters filters;
    switch (symbolId)
    {
        case SymbolId::BtcUsdt:
            filters.priceFactor    = precision().priceFactor(SymbolId::BtcUsdt);
            filters.quantityFactor = precision().quantityFactor(SymbolId::BtcUsdt);
            filters.minQuantityLots = 1LL;    // 0.00001 BTC in lots
            filters.minNotionalTicks = 500LL; // $5 minimum notional
            break;
        case SymbolId::EthUsdt:
            filters.priceFactor    = precision().priceFactor(SymbolId::EthUsdt);
            filters.quantityFactor = precision().quantityFactor(SymbolId::EthUsdt);
            filters.minQuantityLots = 1LL;
            filters.minNotionalTicks = 500LL;
            break;
        case SymbolId::EthBtc:
            filters.priceFactor    = precision().priceFactor(SymbolId::EthBtc);
            filters.quantityFactor = precision().quantityFactor(SymbolId::EthBtc);
            filters.minQuantityLots = 1LL;
            filters.minNotionalTicks = 0LL;  // ETHBTC notional in BTC; skip check
            break;
        default:
            break;
    }
    filters.loaded = true;
    return filters;
}

const char* symbolIdToName(SymbolId symbolId) noexcept
{
    switch (symbolId)
    {
        case SymbolId::BtcUsdt: return "BTCUSDT";
        case SymbolId::EthUsdt: return "ETHUSDT";
        case SymbolId::EthBtc:  return "ETHBTC";
        default:                return "";
    }
}

}  // anonymous namespace

// ---------------------------------------------------------------------------
// ExchangeInfo
// ---------------------------------------------------------------------------

const SymbolFilters& ExchangeInfo::filtersFor(SymbolId symbolId) const noexcept
{
    switch (symbolId)
    {
        case SymbolId::BtcUsdt: return btcUsdt;
        case SymbolId::EthUsdt: return ethUsdt;
        case SymbolId::EthBtc:  return ethBtc;
        default:                return btcUsdt;  // fallback
    }
}

bool ExchangeInfo::isFullyLoaded() const noexcept
{
    return btcUsdt.loaded && ethUsdt.loaded && ethBtc.loaded;
}

// ---------------------------------------------------------------------------
// ExchangeInfoLoader
// ---------------------------------------------------------------------------

ExchangeInfoLoader::ExchangeInfoLoader(HttpRestClient& client, bool useTestnet)
    : client_{ client }
    , useTestnet_{ useTestnet }
{}

bool ExchangeInfoLoader::load() noexcept
{
    bool allOk = true;
    allOk &= loadSymbol(SymbolId::BtcUsdt);
    allOk &= loadSymbol(SymbolId::EthUsdt);
    allOk &= loadSymbol(SymbolId::EthBtc);
    return allOk;
}

const ExchangeInfo& ExchangeInfoLoader::info() const noexcept
{
    return info_;
}

bool ExchangeInfoLoader::loadSymbol(SymbolId symbolId) noexcept
{
    const char* symbolName = symbolIdToName(symbolId);
    const std::string host =
        useTestnet_ ? "testnet.binance.vision" : "api.binance.com";

    std::string path = "/api/v3/exchangeInfo?symbol=";
    path += symbolName;

    const auto response = client_.get(host, path);
    if (response.statusCode != 200 || response.body.empty())
    {
        std::fprintf(stderr,
                     "[ExchangeInfoLoader] Failed to fetch exchangeInfo for %s"
                     " (HTTP %d) — using compile-time defaults\n",
                     symbolName, response.statusCode);
        // Use compile-time defaults so engine can continue.
        SymbolFilters& dest = (symbolId == SymbolId::BtcUsdt) ? info_.btcUsdt :
                              (symbolId == SymbolId::EthUsdt)  ? info_.ethUsdt :
                                                                  info_.ethBtc;
        dest = defaultFilters(symbolId);
        return false;
    }

    const std::string& body = response.body;

    // Find the symbol section.
    std::string symbolSearch = "\"symbol\":\"";
    symbolSearch += symbolName;
    const auto symbolPos = body.find(symbolSearch);
    if (symbolPos == std::string::npos)
    {
        std::fprintf(stderr, "[ExchangeInfoLoader] Symbol %s not found in response\n",
                     symbolName);
        SymbolFilters& dest = (symbolId == SymbolId::BtcUsdt) ? info_.btcUsdt :
                              (symbolId == SymbolId::EthUsdt)  ? info_.ethUsdt :
                                                                  info_.ethBtc;
        dest = defaultFilters(symbolId);
        return false;
    }

    // Search for filters within this symbol's section.
    const auto filtersPos = body.find("\"filters\"", symbolPos);
    if (filtersPos == std::string::npos)
    {
        SymbolFilters& dest = (symbolId == SymbolId::BtcUsdt) ? info_.btcUsdt :
                              (symbolId == SymbolId::EthUsdt)  ? info_.ethUsdt :
                                                                  info_.ethBtc;
        dest = defaultFilters(symbolId);
        return false;
    }

    SymbolFilters filters;

    int64_t stepFactor  = 0;
    int64_t minQtyLots  = 0;
    int64_t priceFactor = 0;
    int64_t minNotional = 0;

    if (parseLotSizeFilter(body, filtersPos, minQtyLots, stepFactor))
    {
        filters.quantityFactor  = stepFactor;
        filters.minQuantityLots = minQtyLots;
    }
    else
    {
        // Keep compile-time defaults.
        filters.quantityFactor  = defaultFilters(symbolId).quantityFactor;
        filters.minQuantityLots = defaultFilters(symbolId).minQuantityLots;
    }

    if (parsePriceFilter(body, filtersPos, priceFactor))
        filters.priceFactor = priceFactor;
    else
        filters.priceFactor = defaultFilters(symbolId).priceFactor;

    if (parseMinNotionalFilter(body, filtersPos, filters.priceFactor, minNotional))
        filters.minNotionalTicks = minNotional;
    else
        filters.minNotionalTicks = defaultFilters(symbolId).minNotionalTicks;

    filters.loaded = true;

    SymbolFilters& dest = (symbolId == SymbolId::BtcUsdt) ? info_.btcUsdt :
                          (symbolId == SymbolId::EthUsdt)  ? info_.ethUsdt :
                                                              info_.ethBtc;
    dest = filters;

    std::printf("[ExchangeInfoLoader] %s: priceFactor=%lld quantityFactor=%lld"
                " minQty=%lld lots minNotional=%lld ticks\n",
                symbolName,
                static_cast<long long>(filters.priceFactor),
                static_cast<long long>(filters.quantityFactor),
                static_cast<long long>(filters.minQuantityLots),
                static_cast<long long>(filters.minNotionalTicks));
    return true;
}

}  // namespace arbitrage::exchange
