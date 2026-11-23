#pragma once

// RulesTestSupport.hpp — shared helpers for the exchange-rules and guard tests.

#include "exchange/inc/ExchangeRulesGuard.hpp"

#include <atomic>
#include <cstdio>
#include <deque>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace arbitrage::test {

// ---------------------------------------------------------------------------
// Real exchangeInfo captures (see engine/validation/fixtures).
// ---------------------------------------------------------------------------
inline std::string readFixture(const std::string& name)
{
    std::ifstream file{ std::string{ ARBITRAGE_FIXTURE_DIR } + "/" + name, std::ios::binary };
    std::ostringstream buffer;
    buffer << file.rdbuf();
    return buffer.str();
}

// Replaces the first occurrence of `from`, aborting if there is none so a mutation
// test can never pass because its pattern stopped matching.
inline std::string replaceFirst(std::string text, const std::string& from, const std::string& to)
{
    const std::size_t position = text.find(from);
    if (position == std::string::npos)
    {
        std::fprintf(stderr, "replaceFirst: pattern not found: %s\n", from.c_str());
        std::abort();
    }
    text.replace(position, from.size(), to);
    return text;
}

// Replaces exactly one occurrence of `from` (asserting there is exactly one), so a
// mutation test can never silently pass because its pattern stopped matching.
inline std::string replaceOnce(std::string text, const std::string& from, const std::string& to)
{
    const std::size_t first = text.find(from);
    if (first == std::string::npos || text.find(from, first + 1) != std::string::npos)
    {
        std::fprintf(stderr, "replaceOnce: pattern must occur exactly once: %s\n", from.c_str());
        std::abort();
    }
    text.replace(first, from.size(), to);
    return text;
}

// ---------------------------------------------------------------------------
// Synthetic exchangeInfo: lets a test dial any rule without editing the captures.
// ---------------------------------------------------------------------------
struct SyntheticSymbol
{
    std::string name{ "BTCUSDT" };
    std::string status{ "TRADING" };
    bool        spotAllowed{ true };
    bool        marketOrders{ true };

    std::string minPrice{ "0.01000000" };
    std::string maxPrice{ "1000000.00000000" };
    std::string tick{ "0.01000000" };

    std::string lotMin{ "0.00001000" };
    std::string lotMax{ "9000.00000000" };
    std::string step{ "0.00001000" };

    bool        marketLot{ true };
    std::string marketMin{ "0.00000000" };
    std::string marketMax{ "1000.00000000" };
    std::string marketStep{ "0.00000000" };

    bool        notional{ true };
    bool        legacyNotional{ false };   // emit MIN_NOTIONAL instead of NOTIONAL
    std::string minNotional{ "5.00000000" };
    std::string maxNotional{ "9000000.00000000" };
    bool        applyMin{ true };
    bool        applyMax{ false };
};

inline std::string buildSymbolJson(const SyntheticSymbol& symbol)
{
    std::string json = "{\"symbol\":\"" + symbol.name + "\",\"status\":\"" + symbol.status +
        "\",\"baseAssetPrecision\":8,\"quoteAssetPrecision\":8,\"orderTypes\":[\"LIMIT\"" +
        std::string{ symbol.marketOrders ? ",\"MARKET\"" : "" } + "]," +
        "\"isSpotTradingAllowed\":" + (symbol.spotAllowed ? "true" : "false") + ",\"filters\":[" +
        "{\"filterType\":\"PRICE_FILTER\",\"minPrice\":\"" + symbol.minPrice + "\",\"maxPrice\":\"" +
        symbol.maxPrice + "\",\"tickSize\":\"" + symbol.tick + "\"}," +
        "{\"filterType\":\"LOT_SIZE\",\"minQty\":\"" + symbol.lotMin + "\",\"maxQty\":\"" +
        symbol.lotMax + "\",\"stepSize\":\"" + symbol.step + "\"}";
    if (symbol.marketLot)
        json += ",{\"filterType\":\"MARKET_LOT_SIZE\",\"minQty\":\"" + symbol.marketMin +
                "\",\"maxQty\":\"" + symbol.marketMax + "\",\"stepSize\":\"" + symbol.marketStep + "\"}";
    if (symbol.notional && symbol.legacyNotional)
        json += ",{\"filterType\":\"MIN_NOTIONAL\",\"minNotional\":\"" + symbol.minNotional +
                "\",\"applyToMarket\":" + (symbol.applyMin ? "true" : "false") + ",\"avgPriceMins\":5}";
    else if (symbol.notional)
        json += ",{\"filterType\":\"NOTIONAL\",\"minNotional\":\"" + symbol.minNotional +
                "\",\"applyMinToMarket\":" + (symbol.applyMin ? "true" : "false") +
                ",\"maxNotional\":\"" + symbol.maxNotional + "\",\"applyMaxToMarket\":" +
                (symbol.applyMax ? "true" : "false") + ",\"avgPriceMins\":5}";
    json += "]}";
    return json;
}

inline std::string buildExchangeInfo(const std::vector<SyntheticSymbol>& symbols)
{
    std::string json = "{\"timezone\":\"UTC\",\"serverTime\":1,\"symbols\":[";
    for (std::size_t index = 0; index < symbols.size(); ++index)
    {
        if (index != 0)
            json += ",";
        json += buildSymbolJson(symbols[index]);
    }
    json += "]}";
    return json;
}

// The three symbols with today's real values.
inline std::vector<SyntheticSymbol> realisticSymbols()
{
    SyntheticSymbol btc;
    btc.name = "BTCUSDT";

    SyntheticSymbol eth;
    eth.name = "ETHUSDT";
    eth.step = "0.00010000";
    eth.lotMin = "0.00010000";

    SyntheticSymbol ethBtc;
    ethBtc.name = "ETHBTC";
    ethBtc.tick = "0.00001000";
    ethBtc.minPrice = "0.00001000";
    ethBtc.step = "0.00010000";
    ethBtc.lotMin = "0.00010000";
    ethBtc.minNotional = "0.00010000";

    return { btc, eth, ethBtc };
}

// ---------------------------------------------------------------------------
// FakeVenue — a controllable stand-in for an exchange endpoint.
//   * serves `body`, or queued one-shot bodies first (for "transient glitch" tests)
//   * can be made unreachable (empty response)
//   * counts calls
// ---------------------------------------------------------------------------
class FakeVenue
{
public:
    explicit FakeVenue(std::string initialBody) : state_{ std::make_shared<State>() }
    {
        state_->body = std::move(initialBody);
    }

    void setBody(std::string body)
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->body = std::move(body);
    }
    void setReachable(bool reachable)
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->reachable = reachable;
    }
    // The next fetches return these bodies in order, then fall back to `body`.
    void enqueue(std::string body)
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->queue.push_back(std::move(body));
    }
    [[nodiscard]] int calls() const { return state_->calls.load(); }

    [[nodiscard]] arbitrage::exchange::RulesVenue venue(std::string name = "fake") const
    {
        std::shared_ptr<State> state = state_;
        arbitrage::exchange::RulesVenue result;
        result.name  = std::move(name);
        result.fetch = [state]() -> std::string {
            state->calls.fetch_add(1);
            std::lock_guard<std::mutex> lock(state->mutex);
            if (!state->reachable)
                return {};
            if (!state->queue.empty())
            {
                std::string next = std::move(state->queue.front());
                state->queue.pop_front();
                return next;
            }
            return state->body;
        };
        return result;
    }

private:
    struct State
    {
        std::mutex              mutex;
        std::string             body;
        bool                    reachable{ true };
        std::deque<std::string> queue;
        std::atomic<int>        calls{ 0 };
    };
    std::shared_ptr<State> state_;
};

// A guard config that never sleeps and verifies quickly.
inline arbitrage::exchange::RulesGuardConfig fastGuardConfig()
{
    arbitrage::exchange::RulesGuardConfig config;
    config.refreshIntervalMs    = 20;
    config.maxUnverifiedMs      = 60'000;
    config.confirmDelayMs       = 0;
    config.filterRejectLimit    = 3;
    config.filterRejectWindowMs = 60'000;
    config.startupAttempts      = 3;
    config.startupRetryDelayMs  = 1;
    return config;
}

// A guard that has already verified the real mainnet capture.  Does not install the
// process-global precision table.
struct VerifiedGuard
{
    FakeVenue                                        venue{ readFixture("exchangeinfo_mainnet.json") };
    std::unique_ptr<arbitrage::exchange::ExchangeRulesGuard> guard;

    VerifiedGuard()
    {
        guard = std::make_unique<arbitrage::exchange::ExchangeRulesGuard>(
            venue.venue("order"), arbitrage::exchange::RulesVenue{}, fastGuardConfig());
        const auto result = guard->initialize(/*installProcessPrecision=*/false);
        if (result != arbitrage::exchange::StartupResult::Ready)
        {
            std::fprintf(stderr, "VerifiedGuard: initialize failed\n");
            std::abort();
        }
    }
};

}  // namespace arbitrage::test
