#pragma once

// BinanceTypes.hpp — fixed-size, trivially-copyable types shared by every
// Phase 1 component.  Header-only: no .cpp, no heap allocation, all values
// are compile-time constants or POD structs.
//
// Fixed-point scales are NOT defined here: they come from the PrecisionTable
// (PrecisionTable.hpp), derived from the exchange's live tickSize/stepSize.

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
// PriceLevel — one bid or ask entry in a depth update.
//   priceTicks   = price_string × precision().priceFactor(symbol)
//   quantityLots = qty_string   × precision().quantityFactor(symbol)
// quantityLots == 0  → delete this price level from the book (Binance protocol).
// ---------------------------------------------------------------------------
struct PriceLevel
{
    int64_t priceTicks;
    int64_t quantityLots;
};

// ---------------------------------------------------------------------------
// DepthUpdateKind — what a ring element means to the book.
//   Delta      incremental change to an already-seeded book (the stream).
//   Snapshot   the complete book for the symbol: replaces whatever the book held
//              and marks it valid.
//   Invalidate the I/O thread no longer vouches for this symbol's book (gap,
//              reconnect, dropped update): the book is emptied and ignores
//              deltas until the next Snapshot.
// Zero-initialised updates are Deltas, which is what the replay / simulation
// paths build.
// ---------------------------------------------------------------------------
enum class DepthUpdateKind : uint8_t
{
    Delta      = 0,
    Snapshot   = 1,
    Invalidate = 2,
};

// ---------------------------------------------------------------------------
// DepthUpdate — fixed-size SPSC ring element for the I/O → hot-thread channel.
//
// Maximum levels per update: measured on the live @100ms streams (13k levels,
// 45 s) a single event carries up to 73 (BTCUSDT) / 76 (ETHUSDT) changed
// levels per side, and more than 20 in ~2–5% of events — so a 20-level cap
// overflowed under NORMAL conditions.  128 covers the observed maximum with
// margin and is >= the 100-level REST snapshot.  A frame that still exceeds it
// is never applied: the symbol is invalidated and resynchronised.
//
// sizeof(DepthUpdate) = 4144 bytes; SpscRing<DepthUpdate, 4096> ≈ 17 MB (heap).
// Measured push+pop cost of the larger element: ~50 ns -> ~300 ns per update at
// 100 ms cadence per symbol — noted as the motivation for a zero-copy ring.
// ---------------------------------------------------------------------------
inline constexpr std::size_t kMaxPriceLevelsPerUpdate = 128u;

struct DepthUpdate
{
    SymbolId        symbolId;
    uint8_t         isSynchronized;  // set by BinanceBookSynchronizer: 1=valid, 0=skip
    DepthUpdateKind kind;            // Delta unless the I/O thread says otherwise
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

static_assert(sizeof(DepthUpdate) == 48u + 2u * kMaxPriceLevelsPerUpdate * sizeof(PriceLevel),
    "DepthUpdate layout changed: the header must stay 48 bytes (no new hidden padding)");

static_assert(sizeof(DepthUpdate) <= 4352u,
    "DepthUpdate size budget exceeded — it is copied through the ring on every update");

}  // namespace arbitrage::exchange
