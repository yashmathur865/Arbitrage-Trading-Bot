#pragma once

// CrossRateSnapshot.hpp — top-of-book snapshot across all three triangular-
// arbitrage symbols, stamped with an rdtsc timestamp.
//
// Captured by HotThread after every book update and forwarded to the strategy
// layer (Phase C).  The strategy uses the three best bid/ask pairs to evaluate
// triangular arbitrage opportunities in fixed-point arithmetic.
//
// allSymbolsSynchronized is false whenever any book has zero levels on either
// side (startup, reconnect, gap).  The strategy must not act on a partial
// snapshot.
//
// Implementation in CrossRateSnapshot.cpp.

#include "book/inc/ThreeSymbolBook.hpp"
#include "exchange/inc/BinanceTypes.hpp"
#include "harness/inc/CpuClock.hpp"

#include <cstdint>
#include <type_traits>

namespace arbitrage::book {

// ---------------------------------------------------------------------------
struct CrossRateSnapshot
{
    uint64_t captureTimestampTicks{ 0u };  // rdtsc at time of capture

    // BTCUSDT top-of-book
    int64_t btcUsdtBestBidPriceTicks{ 0 };
    int64_t btcUsdtBestAskPriceTicks{ 0 };
    int64_t btcUsdtBestBidQuantityLots{ 0 };
    int64_t btcUsdtBestAskQuantityLots{ 0 };

    // ETHUSDT top-of-book
    int64_t ethUsdtBestBidPriceTicks{ 0 };
    int64_t ethUsdtBestAskPriceTicks{ 0 };
    int64_t ethUsdtBestBidQuantityLots{ 0 };
    int64_t ethUsdtBestAskQuantityLots{ 0 };

    // ETHBTC top-of-book
    int64_t ethBtcBestBidPriceTicks{ 0 };
    int64_t ethBtcBestAskPriceTicks{ 0 };
    int64_t ethBtcBestBidQuantityLots{ 0 };
    int64_t ethBtcBestAskQuantityLots{ 0 };

    // False when any book has zero bid or ask levels — strategy must not trade.
    bool allSymbolsSynchronized{ false };
};

static_assert(std::is_trivially_copyable_v<CrossRateSnapshot>,
    "CrossRateSnapshot must be trivially copyable for SPSC ring transport");

// captureFromBook — fills a CrossRateSnapshot from ThreeSymbolBook's current
// top-of-book state and stamps the rdtsc.  Called by HotThread after each
// applyDepthUpdate(); the book arrays are already L1-hot.
[[nodiscard]] CrossRateSnapshot captureFromBook(
    const ThreeSymbolBook& tripleBook) noexcept;

}  // namespace arbitrage::book
