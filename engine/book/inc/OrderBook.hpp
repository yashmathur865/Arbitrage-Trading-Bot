#pragma once

// OrderBook.hpp — single-symbol flat-array order book.
//
// Maintains the top kMaxBookDepth bid and ask price levels for one trading symbol.
// Applies Binance depth-delta semantics: quantityLots == 0 means "delete this level".
//
// Bids: sorted descending by priceTicks (best bid = index 0, highest price).
// Asks: sorted ascending  by priceTicks (best ask = index 0, lowest price).
//
// All mutations are O(kMaxBookDepth) — linear scan + shift over a small, cache-hot array.
// Implementation in OrderBook.cpp; no heap allocation, no virtual calls.

#include "exchange/inc/BinanceTypes.hpp"

#include <cstdint>

namespace arbitrage::book {

// ---------------------------------------------------------------------------
// kMaxBookDepth: maximum number of price levels tracked per side per symbol.
//
// Matches kMaxPriceLevelsPerUpdate so a single DepthUpdate can never carry
// more changed levels than the book tracks depth.
// ---------------------------------------------------------------------------
inline constexpr std::size_t kMaxBookDepth = 20u;

// ---------------------------------------------------------------------------
class OrderBook
{
public:
    // Construct with a known symbol.  All counts initialise to zero.
    explicit OrderBook(arbitrage::exchange::SymbolId symbolId) noexcept
        : symbolId_{ symbolId }
    {}

    // Default constructor required for stack/aggregate allocation
    // (e.g. ThreeSymbolBook's books_ array).  Call reset(symbolId) after.
    OrderBook() noexcept = default;

    // Applies all bid and ask deltas from one DepthUpdate.
    // If update.isSynchronized == 0 the call returns immediately — the book
    // never sees unsynchronised data.
    void applyDepthUpdate(const arbitrage::exchange::DepthUpdate& update) noexcept;

    // Resets the book for a new connection: sets symbolId and zeroes counts.
    void reset(arbitrage::exchange::SymbolId symbolId) noexcept;

    // Zeroes bid/ask counts without changing symbolId.
    // Used when the synchroniser signals GapDetected or SnapshotStale.
    void reset() noexcept;

    // -----------------------------------------------------------------------
    // Read accessors — safe to call from the hot thread at any time.
    // Defined inline here: each is a single conditional load, no logic.
    // -----------------------------------------------------------------------

    [[nodiscard]] arbitrage::exchange::SymbolId symbolId() const noexcept
    {
        return symbolId_;
    }

    [[nodiscard]] uint32_t bidLevelCount() const noexcept { return bidCount_; }
    [[nodiscard]] uint32_t askLevelCount() const noexcept { return askCount_; }

    // Best bid: the highest bid price in the book. Returns 0 when empty.
    [[nodiscard]] int64_t bestBidPriceTicks()   const noexcept
    {
        return bidCount_ > 0u ? bidLevels_[0].priceTicks   : 0;
    }
    [[nodiscard]] int64_t bestBidQuantityLots() const noexcept
    {
        return bidCount_ > 0u ? bidLevels_[0].quantityLots : 0;
    }

    // Best ask: the lowest ask price in the book. Returns 0 when empty.
    [[nodiscard]] int64_t bestAskPriceTicks()   const noexcept
    {
        return askCount_ > 0u ? askLevels_[0].priceTicks   : 0;
    }
    [[nodiscard]] int64_t bestAskQuantityLots() const noexcept
    {
        return askCount_ > 0u ? askLevels_[0].quantityLots : 0;
    }

    // Indexed level access for checksum computation and replay verification.
    // levelIndex must be < bidLevelCount() / askLevelCount() respectively.
    [[nodiscard]] const arbitrage::exchange::PriceLevel&
        bidLevel(uint32_t levelIndex) const noexcept
    {
        return bidLevels_[levelIndex];
    }
    [[nodiscard]] const arbitrage::exchange::PriceLevel&
        askLevel(uint32_t levelIndex) const noexcept
    {
        return askLevels_[levelIndex];
    }

private:
    arbitrage::exchange::SymbolId symbolId_{ arbitrage::exchange::SymbolId::BtcUsdt };

    uint32_t bidCount_{ 0u };
    uint32_t askCount_{ 0u };

    // alignas(64): cache-line-align both arrays so index-0 (best bid / best ask)
    // always lands on a fresh cache line.  Each side is 20 × 16 = 320 bytes.
    alignas(64) arbitrage::exchange::PriceLevel bidLevels_[kMaxBookDepth]{};
    alignas(64) arbitrage::exchange::PriceLevel askLevels_[kMaxBookDepth]{};

    // Applies one Binance depth-delta to a sorted flat array.
    //
    // isDescendingSort == true  → bids  (highest price first)
    // isDescendingSort == false → asks  (lowest  price first)
    //
    // Semantics:
    //   quantityLots > 0  → insert new level or update existing level in-place.
    //   quantityLots == 0 → delete the level at priceTicks (no-op if not present).
    //
    // When inserting and the array is already full (count == kMaxBookDepth), the
    // new level is accepted only if it is better than the current worst level;
    // the worst level is then silently evicted to make room.
    static void applyDelta(arbitrage::exchange::PriceLevel* levels,
                           uint32_t&                        count,
                           int64_t                          priceTicks,
                           int64_t                          quantityLots,
                           bool                             isDescendingSort) noexcept;
};

}  // namespace arbitrage::book

