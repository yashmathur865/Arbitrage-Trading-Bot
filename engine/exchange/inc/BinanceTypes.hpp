#pragma once

// BinanceTypes.hpp — fixed-size, trivially-copyable types shared by every
// Phase 1 component.  Header-only: no .cpp, no heap allocation, all values
// are compile-time constants or POD structs.
//
// Precision factors are hardcoded for Phase 1.
// Phase C will fetch tickSize / stepSize from GET /api/v3/exchangeInfo and
// replace these constants with runtime values loaded from the JSON config.

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace arbitrage::exchange {

// ---------------------------------------------------------------------------
// SymbolId — compile-time enum over the three triangular-arbitrage pairs.
// ---------------------------------------------------------------------------
enum class SymbolId : uint8_t
{
    BtcUsdt = 0,
    EthUsdt = 1,
    EthBtc  = 2,
    Count   = 3,
};

// ---------------------------------------------------------------------------
// Fixed-point precision multipliers (Phase 1: hardcoded per Binance filters).
//
// priceTicks  = price_string  × priceFactor   (integer, no fractional part)
// quantityLots = qty_string   × quantityFactor (integer, no fractional part)
//
// Example: "50000.01" BTCUSDT bid → priceTicks = 5000001 (× 100)
// ---------------------------------------------------------------------------

// BTCUSDT  tickSize=0.01   stepSize=0.00001
inline constexpr int64_t kPriceFactor_BtcUsdt    =         100LL;
inline constexpr int64_t kQuantityFactor_BtcUsdt =     100'000LL;

// ETHUSDT  tickSize=0.01   stepSize=0.0001
inline constexpr int64_t kPriceFactor_EthUsdt    =         100LL;
inline constexpr int64_t kQuantityFactor_EthUsdt =      10'000LL;

// ETHBTC   tickSize=0.000001  stepSize=0.0001
inline constexpr int64_t kPriceFactor_EthBtc     =   1'000'000LL;
inline constexpr int64_t kQuantityFactor_EthBtc  =      10'000LL;

// ---------------------------------------------------------------------------
// PriceLevel — one bid or ask entry in a depth update.
// quantityLots == 0  → delete this price level from the book (Binance protocol).
// ---------------------------------------------------------------------------
struct PriceLevel
{
    int64_t priceTicks;
    int64_t quantityLots;
};

// ---------------------------------------------------------------------------
// DepthUpdate — fixed-size SPSC ring element for the I/O → hot-thread channel.
//
// Maximum levels per update: Binance @100ms depth streams deliver ≤ 10–15
// changed levels per event in practice.  kMaxPriceLevelsPerUpdate = 20 gives
// comfortable headroom without wasting ring-buffer space.
//
// sizeof(DepthUpdate) ≈ 688 bytes.
// SpscRing<DepthUpdate, 4096> ≈ 2.7 MB ring.
// ---------------------------------------------------------------------------
inline constexpr std::size_t kMaxPriceLevelsPerUpdate = 20u;

struct DepthUpdate
{
    SymbolId symbolId;
    uint8_t  isSynchronized;         // set by BinanceBookSynchronizer: 1=valid, 0=skip
    uint32_t bidLevelCount;
    uint32_t askLevelCount;
    uint64_t firstUpdateId;          // U field: first update ID in this event
    uint64_t finalUpdateId;          // u field: last  update ID in this event
    int64_t  eventTimestampMs;       // E field: exchange-side event time (ms epoch)
    uint64_t receiveTimestampTicks;  // rdtsc stamped by I/O thread at frame receipt

    PriceLevel bidLevels[kMaxPriceLevelsPerUpdate];
    PriceLevel askLevels[kMaxPriceLevelsPerUpdate];
};

static_assert(std::is_trivially_copyable_v<DepthUpdate>,
    "DepthUpdate must be trivially copyable for use in SpscRing");

static_assert(sizeof(DepthUpdate) <= 700u,
    "DepthUpdate size budget exceeded — raise kMaxPriceLevelsPerUpdate cautiously");

}  // namespace arbitrage::exchange
