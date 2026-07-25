#pragma once

// BookChecksum.hpp — deterministic book-state summary for replay verification.
//
// A BookChecksum condenses one symbol's full order book into two integers:
//   bidWeightedSum = Σ( priceTicks × quantityLots ) over all tracked bid levels
//   askWeightedSum = Σ( priceTicks × quantityLots ) over all tracked ask levels
//
// Any insertion, deletion, or quantity change produces a different checksum.
// Two independent replay runs of the same recording must produce identical
// checksums on every tick — that is the determinism guarantee.
//
// Overflow analysis (worst case, BTCUSDT):
//   price ≈ 60,000.00  → priceTicks ≈ 6,000,000  (× kPriceFactor_BtcUsdt = 100)
//   qty   ≈      10.0  → quantityLots ≈ 1,000,000  (× kQuantityFactor_BtcUsdt = 100,000)
//   per level: 6,000,000 × 1,000,000 = 6 × 10¹²
//   × 20 levels:                        1.2 × 10¹⁴  ← int64_t max is 9.2 × 10¹⁸. Safe.
//
// Implementation in BookChecksum.cpp.

#include "book/inc/OrderBook.hpp"

#include <cstdint>

namespace arbitrage::book {

// ---------------------------------------------------------------------------
struct BookChecksum
{
    int64_t  bidWeightedSum{ 0 };  // Σ( priceTicks × quantityLots ) over bids
    int64_t  askWeightedSum{ 0 };  // Σ( priceTicks × quantityLots ) over asks
    uint32_t bidLevelCount{ 0u };
    uint32_t askLevelCount{ 0u };

    [[nodiscard]] bool operator==(const BookChecksum& other) const noexcept
    {
        return bidWeightedSum == other.bidWeightedSum
            && askWeightedSum == other.askWeightedSum
            && bidLevelCount  == other.bidLevelCount
            && askLevelCount  == other.askLevelCount;
    }

    [[nodiscard]] bool operator!=(const BookChecksum& other) const noexcept
    {
        return !(*this == other);
    }
};

// computeChecksum — reads every level of the book and returns its checksum.
// All data touched here is already L1-hot from the preceding applyDepthUpdate().
[[nodiscard]] BookChecksum computeChecksum(const OrderBook& book) noexcept;

}  // namespace arbitrage::book
