#include "book/inc/OrderBook.hpp"

#include <cstring>

namespace arbitrage::book {

// ---------------------------------------------------------------------------
// applyDepthUpdate
// ---------------------------------------------------------------------------

void OrderBook::applyDepthUpdate(
    const arbitrage::exchange::DepthUpdate& update) noexcept
{
    using arbitrage::exchange::DepthUpdateKind;

    // Invalidate does not need isSynchronized: it is the I/O thread withdrawing
    // its vouching for this symbol, and must always take effect.
    if (update.kind == DepthUpdateKind::Invalidate)
    {
        bidCount_    = 0u;
        askCount_    = 0u;
        invalidated_ = true;
        return;
    }

    if (update.isSynchronized == 0u)
    {
        return;
    }

    if (update.kind == DepthUpdateKind::Snapshot)
    {
        // A snapshot IS the book: nothing from before it may survive.
        bidCount_    = 0u;
        askCount_    = 0u;
        invalidated_ = false;
    }
    else if (invalidated_)
    {
        // A delta against a book that has lost its base is meaningless.
        return;
    }

    for (uint32_t bidLevelIndex = 0u; bidLevelIndex < update.bidLevelCount; ++bidLevelIndex)
    {
        applyDelta(bidLevels_, bidCount_,
                   update.bidLevels[bidLevelIndex].priceTicks,
                   update.bidLevels[bidLevelIndex].quantityLots,
                   /*isDescendingSort=*/true);
    }

    for (uint32_t askLevelIndex = 0u; askLevelIndex < update.askLevelCount; ++askLevelIndex)
    {
        applyDelta(askLevels_, askCount_,
                   update.askLevels[askLevelIndex].priceTicks,
                   update.askLevels[askLevelIndex].quantityLots,
                   /*isDescendingSort=*/false);
    }
}

// ---------------------------------------------------------------------------
// reset
// ---------------------------------------------------------------------------

void OrderBook::reset(arbitrage::exchange::SymbolId symbolId) noexcept
{
    symbolId_    = symbolId;
    bidCount_    = 0u;
    askCount_    = 0u;
    invalidated_ = false;
}

void OrderBook::reset() noexcept
{
    bidCount_    = 0u;
    askCount_    = 0u;
    invalidated_ = false;
}

// ---------------------------------------------------------------------------
// applyDelta (private static)
//
// Steps:
//   1. Linear scan for an existing level at this price — update or delete in-place.
//   2. If not found and quantityLots == 0 — no-op (delete of missing level).
//   3. Find the sorted insertion point.
//   4. Insert; evict the worst level if the book is already full.
// ---------------------------------------------------------------------------

// static
void OrderBook::applyDelta(arbitrage::exchange::PriceLevel* levels,
                           uint32_t&                        count,
                           int64_t                          priceTicks,
                           int64_t                          quantityLots,
                           bool                             isDescendingSort) noexcept
{
    // -----------------------------------------------------------------------
    // Step 1: Linear scan — search for an existing level at this price.
    // N ≤ kMaxBookDepth == 20; a linear scan is cheaper than binary search
    // at this size (no branch-misprediction on short arrays).
    // -----------------------------------------------------------------------
    for (uint32_t levelIndex = 0u; levelIndex < count; ++levelIndex)
    {
        if (levels[levelIndex].priceTicks == priceTicks)
        {
            if (quantityLots == 0)
            {
                // Delete: shift everything after this slot one position left.
                // memmove handles the overlapping src/dst regions and lets the
                // compiler emit SIMD bulk-copy instructions (AVX/SSE) for the
                // 16-byte-aligned PriceLevel elements.
                const uint32_t shiftCount = count - 1u - levelIndex;
                if (shiftCount > 0u)
                {
                    std::memmove(&levels[levelIndex],
                                 &levels[levelIndex + 1u],
                                 shiftCount * sizeof(arbitrage::exchange::PriceLevel));
                }
                --count;
            }
            else
            {
                // Update quantity in place — the price stays where it is.
                levels[levelIndex].quantityLots = quantityLots;
            }
            return;
        }
    }

    // -----------------------------------------------------------------------
    // Step 2: Price not found.  Deleting a non-existent level is a no-op
    // (Binance sometimes sends 0-quantity deltas for prices we have already
    // removed or never tracked beyond our depth window).
    // -----------------------------------------------------------------------
    if (quantityLots == 0)
    {
        return;
    }

    // -----------------------------------------------------------------------
    // Step 3: Find the sorted insertion point.
    //   Bids (descending): insert before the first level whose price is lower.
    //   Asks (ascending):  insert before the first level whose price is higher.
    // If no such level exists the new entry appends after the last valid slot.
    // -----------------------------------------------------------------------
    uint32_t insertionIndex = count;  // default: append at the end

    for (uint32_t levelIndex = 0u; levelIndex < count; ++levelIndex)
    {
        const bool shouldInsertBefore = isDescendingSort
            ? (priceTicks > levels[levelIndex].priceTicks)
            : (priceTicks < levels[levelIndex].priceTicks);

        if (shouldInsertBefore)
        {
            insertionIndex = levelIndex;
            break;
        }
    }

    // -----------------------------------------------------------------------
    // Step 4: Insert, evicting the worst tracked level if the book is full.
    //
    // Optimisation: if insertionIndex == kMaxBookDepth after Step 3, the new
    // price is worse than or equal to every existing level — Step 3 never found
    // a slot to insert before.  That conclusion is identical to the old
    // "isBetterThanWorst" comparison but requires no extra array read.
    // -----------------------------------------------------------------------
    if (count == kMaxBookDepth)
    {
        if (insertionIndex == kMaxBookDepth)
        {
            return;  // Outside the tracked window; discard.
        }
        // count stays at kMaxBookDepth — the last element is overwritten by
        // the rightward shift below.
    }
    else
    {
        ++count;
    }

    // Shift elements from insertionIndex onward one slot to the right.
    // memmove handles the overlapping regions and enables SIMD bulk-copy.
    const uint32_t shiftCount = count - 1u - insertionIndex;
    if (shiftCount > 0u)
    {
        std::memmove(&levels[insertionIndex + 1u],
                     &levels[insertionIndex],
                     shiftCount * sizeof(arbitrage::exchange::PriceLevel));
    }

    levels[insertionIndex] = arbitrage::exchange::PriceLevel{ priceTicks, quantityLots };
}

}  // namespace arbitrage::book
