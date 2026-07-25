#include <gtest/gtest.h>

#include "book/inc/BookChecksum.hpp"
#include "book/inc/CrossRateSnapshot.hpp"
#include "book/inc/OrderBook.hpp"
#include "book/inc/ThreeSymbolBook.hpp"
#include "replay/inc/ReplayEngine.hpp"
#include "harness/inc/RawMessageRecord.hpp"

// BookUnitTests.cpp — GTest suite for Sub-Phases 2.1–2.6.
//   2.1 OrderBook, 2.2 ThreeSymbolBook, 2.3 BookChecksum + CrossRateSnapshot
//   2.5/2.6 ReplayEngine offline correctness and determinism

#include <cstdio>
#include <cstring>

using namespace arbitrage::book;
using namespace arbitrage::replay;
using namespace arbitrage::exchange;

// ---------------------------------------------------------------------------
// Test helpers
// ---------------------------------------------------------------------------

// Build a DepthUpdate that contains a single synchronized bid delta.
static DepthUpdate makeBidDelta(SymbolId symbolId,
                                int64_t  priceTicks,
                                int64_t  quantityLots) noexcept
{
    DepthUpdate update{};
    update.symbolId       = symbolId;
    update.isSynchronized = 1u;
    update.bidLevelCount  = 1u;
    update.askLevelCount  = 0u;
    update.bidLevels[0]   = PriceLevel{ priceTicks, quantityLots };
    return update;
}

// Build a DepthUpdate that contains a single synchronized ask delta.
static DepthUpdate makeAskDelta(SymbolId symbolId,
                                int64_t  priceTicks,
                                int64_t  quantityLots) noexcept
{
    DepthUpdate update{};
    update.symbolId       = symbolId;
    update.isSynchronized = 1u;
    update.bidLevelCount  = 0u;
    update.askLevelCount  = 1u;
    update.askLevels[0]   = PriceLevel{ priceTicks, quantityLots };
    return update;
}

// Build a DepthUpdate that fills one side with kMaxBookDepth levels.
// Prices step by priceStep starting at priceStart (all quantities = 1).
static DepthUpdate makeFillUpdate(SymbolId symbolId,
                                  bool     isBidSide,
                                  int64_t  priceStart,
                                  int64_t  priceStep) noexcept
{
    DepthUpdate update{};
    update.symbolId       = symbolId;
    update.isSynchronized = 1u;

    if (isBidSide)
    {
        update.bidLevelCount = static_cast<uint32_t>(kMaxBookDepth);
        update.askLevelCount = 0u;
        for (uint32_t levelIndex = 0u; levelIndex < kMaxBookDepth; ++levelIndex)
        {
            update.bidLevels[levelIndex] = PriceLevel{
                priceStart + static_cast<int64_t>(levelIndex) * priceStep, 1LL };
        }
    }
    else
    {
        update.bidLevelCount = 0u;
        update.askLevelCount = static_cast<uint32_t>(kMaxBookDepth);
        for (uint32_t levelIndex = 0u; levelIndex < kMaxBookDepth; ++levelIndex)
        {
            update.askLevels[levelIndex] = PriceLevel{
                priceStart + static_cast<int64_t>(levelIndex) * priceStep, 1LL };
        }
    }
    return update;
}

// Helper: returns true when the book contains the given price on the bid side.
static bool bookHasBidPrice(const OrderBook& book, int64_t priceTicks) noexcept
{
    for (uint32_t levelIndex = 0u; levelIndex < book.bidLevelCount(); ++levelIndex)
    {
        if (book.bidLevel(levelIndex).priceTicks == priceTicks)
        {
            return true;
        }
    }
    return false;
}

// Helper: returns true when the book contains the given price on the ask side.
static bool bookHasAskPrice(const OrderBook& book, int64_t priceTicks) noexcept
{
    for (uint32_t levelIndex = 0u; levelIndex < book.askLevelCount(); ++levelIndex)
    {
        if (book.askLevel(levelIndex).priceTicks == priceTicks)
        {
            return true;
        }
    }
    return false;
}

// Helper: verifies the bid side is strictly descending.
static bool bidsAreDescending(const OrderBook& book) noexcept
{
    for (uint32_t levelIndex = 1u; levelIndex < book.bidLevelCount(); ++levelIndex)
    {
        if (book.bidLevel(levelIndex).priceTicks >= book.bidLevel(levelIndex - 1u).priceTicks)
        {
            return false;
        }
    }
    return true;
}

// Helper: verifies the ask side is strictly ascending.
static bool asksAreAscending(const OrderBook& book) noexcept
{
    for (uint32_t levelIndex = 1u; levelIndex < book.askLevelCount(); ++levelIndex)
    {
        if (book.askLevel(levelIndex).priceTicks <= book.askLevel(levelIndex - 1u).priceTicks)
        {
            return false;
        }
    }
    return true;
}

// ===========================================================================
// Sub-Phase 2.1 — OrderBook
// ===========================================================================

// ---------------------------------------------------------------------------
// Construction and initial state
// ---------------------------------------------------------------------------

TEST(OrderBook, IsEmptyOnConstruction)
{
    OrderBook book{ SymbolId::BtcUsdt };
    EXPECT_EQ(book.bidLevelCount(), 0u);
    EXPECT_EQ(book.askLevelCount(), 0u);
    EXPECT_EQ(book.bestBidPriceTicks(), 0);
    EXPECT_EQ(book.bestAskPriceTicks(), 0);
    EXPECT_EQ(book.symbolId(), SymbolId::BtcUsdt);
}

// ---------------------------------------------------------------------------
// Single-level insertion
// ---------------------------------------------------------------------------

TEST(OrderBook, InsertSingleBidLevel)
{
    OrderBook book{ SymbolId::BtcUsdt };
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 5'000'000LL, 10'000LL));

    ASSERT_EQ(book.bidLevelCount(), 1u);
    EXPECT_EQ(book.bestBidPriceTicks(),   5'000'000LL);
    EXPECT_EQ(book.bestBidQuantityLots(), 10'000LL);
    EXPECT_EQ(book.askLevelCount(), 0u);
}

TEST(OrderBook, InsertSingleAskLevel)
{
    OrderBook book{ SymbolId::EthUsdt };
    book.applyDepthUpdate(makeAskDelta(SymbolId::EthUsdt, 400'000LL, 5'000LL));

    ASSERT_EQ(book.askLevelCount(), 1u);
    EXPECT_EQ(book.bestAskPriceTicks(),   400'000LL);
    EXPECT_EQ(book.bestAskQuantityLots(), 5'000LL);
    EXPECT_EQ(book.bidLevelCount(), 0u);
}

// ---------------------------------------------------------------------------
// Multi-level insertion — sort order verification
// ---------------------------------------------------------------------------

TEST(OrderBook, InsertMultipleBidLevels_AlwaysDescendingSorted)
{
    OrderBook book{ SymbolId::BtcUsdt };
    // Insert in deliberately non-monotonic order.
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 100LL, 1LL));
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 300LL, 1LL));
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 200LL, 1LL));
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 150LL, 1LL));
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 250LL, 1LL));

    ASSERT_EQ(book.bidLevelCount(), 5u);
    EXPECT_TRUE(bidsAreDescending(book));
    EXPECT_EQ(book.bestBidPriceTicks(), 300LL);       // best bid = highest
    EXPECT_EQ(book.bidLevel(4).priceTicks, 100LL);    // worst bid = lowest
}

TEST(OrderBook, InsertMultipleAskLevels_AlwaysAscendingSorted)
{
    OrderBook book{ SymbolId::EthUsdt };
    // Insert in deliberately non-monotonic order.
    book.applyDepthUpdate(makeAskDelta(SymbolId::EthUsdt, 500LL, 1LL));
    book.applyDepthUpdate(makeAskDelta(SymbolId::EthUsdt, 300LL, 1LL));
    book.applyDepthUpdate(makeAskDelta(SymbolId::EthUsdt, 400LL, 1LL));
    book.applyDepthUpdate(makeAskDelta(SymbolId::EthUsdt, 350LL, 1LL));
    book.applyDepthUpdate(makeAskDelta(SymbolId::EthUsdt, 450LL, 1LL));

    ASSERT_EQ(book.askLevelCount(), 5u);
    EXPECT_TRUE(asksAreAscending(book));
    EXPECT_EQ(book.bestAskPriceTicks(), 300LL);       // best ask = lowest
    EXPECT_EQ(book.askLevel(4).priceTicks, 500LL);    // worst ask = highest
}

// ---------------------------------------------------------------------------
// In-place quantity update (same price, new quantity)
// ---------------------------------------------------------------------------

TEST(OrderBook, UpdateExistingBidLevel_CountUnchanged)
{
    OrderBook book{ SymbolId::BtcUsdt };
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 1000LL, 50LL));
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 2000LL, 30LL));
    ASSERT_EQ(book.bidLevelCount(), 2u);

    // Update the quantity at 1000 — count must stay at 2.
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 1000LL, 99LL));

    EXPECT_EQ(book.bidLevelCount(), 2u);
    EXPECT_TRUE(bidsAreDescending(book));
    EXPECT_TRUE(bookHasBidPrice(book, 1000LL));

    // Find the level and verify the new quantity.
    for (uint32_t levelIndex = 0u; levelIndex < book.bidLevelCount(); ++levelIndex)
    {
        if (book.bidLevel(levelIndex).priceTicks == 1000LL)
        {
            EXPECT_EQ(book.bidLevel(levelIndex).quantityLots, 99LL);
        }
    }
}

// ---------------------------------------------------------------------------
// Deletion
// ---------------------------------------------------------------------------

TEST(OrderBook, DeleteMidBookBidLevel_ShiftIsCorrect)
{
    OrderBook book{ SymbolId::BtcUsdt };
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 300LL, 1LL));
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 200LL, 1LL));
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 100LL, 1LL));
    ASSERT_EQ(book.bidLevelCount(), 3u);

    // Delete the middle level (200) with quantity == 0.
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 200LL, 0LL));

    ASSERT_EQ(book.bidLevelCount(), 2u);
    EXPECT_FALSE(bookHasBidPrice(book, 200LL));
    EXPECT_TRUE(bookHasBidPrice(book, 300LL));
    EXPECT_TRUE(bookHasBidPrice(book, 100LL));
    EXPECT_TRUE(bidsAreDescending(book));
    EXPECT_EQ(book.bestBidPriceTicks(), 300LL);
}

TEST(OrderBook, DeleteBestBidLevel_NextBestBecomesTop)
{
    OrderBook book{ SymbolId::BtcUsdt };
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 300LL, 1LL));
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 200LL, 1LL));
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 100LL, 1LL));

    // Remove the best bid (300).
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 300LL, 0LL));

    ASSERT_EQ(book.bidLevelCount(), 2u);
    EXPECT_EQ(book.bestBidPriceTicks(), 200LL);
    EXPECT_TRUE(bidsAreDescending(book));
}

TEST(OrderBook, DeleteNonExistentBidLevel_NoOp)
{
    OrderBook book{ SymbolId::BtcUsdt };
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 500LL, 10LL));
    ASSERT_EQ(book.bidLevelCount(), 1u);

    // Delete a price not in the book.
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 999LL, 0LL));

    EXPECT_EQ(book.bidLevelCount(), 1u);
    EXPECT_EQ(book.bestBidPriceTicks(), 500LL);
}

TEST(OrderBook, DeleteFromEmptyBook_NoOp)
{
    OrderBook book{ SymbolId::EthBtc };
    ASSERT_EQ(book.bidLevelCount(), 0u);

    book.applyDepthUpdate(makeBidDelta(SymbolId::EthBtc, 1000LL, 0LL));

    EXPECT_EQ(book.bidLevelCount(), 0u);
}

// ---------------------------------------------------------------------------
// Depth-window enforcement (eviction when full)
// ---------------------------------------------------------------------------

TEST(OrderBook, EvictWorstBidWhenFull_DiscardOutsideWindow)
{
    OrderBook book{ SymbolId::BtcUsdt };

    // Fill the book with bids at prices 100, 200, ..., 2000.
    // After sorting (descending): [2000, 1900, ..., 200, 100].
    book.applyDepthUpdate(
        makeFillUpdate(SymbolId::BtcUsdt, /*isBidSide=*/true, /*priceStart=*/100LL,
                       /*priceStep=*/100LL));

    ASSERT_EQ(book.bidLevelCount(), kMaxBookDepth);
    EXPECT_EQ(book.bidLevel(kMaxBookDepth - 1u).priceTicks, 100LL);  // worst bid

    // Insert price 50 — worse than the worst (100) → must be discarded.
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 50LL, 1LL));

    EXPECT_EQ(book.bidLevelCount(), kMaxBookDepth);      // count unchanged
    EXPECT_FALSE(bookHasBidPrice(book, 50LL));            // 50 not present
    EXPECT_TRUE(bookHasBidPrice(book, 100LL));            // 100 still there
}

TEST(OrderBook, EvictWorstBidWhenFull_InsertBetter_OldWorstEvicted)
{
    OrderBook book{ SymbolId::BtcUsdt };

    // Fill with bids at 200, 400, ..., 4000 (step 200).
    // Sorted: [4000, 3800, ..., 400, 200]. Worst bid = 200.
    book.applyDepthUpdate(
        makeFillUpdate(SymbolId::BtcUsdt, /*isBidSide=*/true, /*priceStart=*/200LL,
                       /*priceStep=*/200LL));

    ASSERT_EQ(book.bidLevelCount(), kMaxBookDepth);
    ASSERT_EQ(book.bidLevel(kMaxBookDepth - 1u).priceTicks, 200LL);

    // Insert 300 — better than 200, worse than 400 → 200 is evicted, 300 inserted.
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 300LL, 7LL));

    EXPECT_EQ(book.bidLevelCount(), kMaxBookDepth);
    EXPECT_FALSE(bookHasBidPrice(book, 200LL));    // evicted
    EXPECT_TRUE(bookHasBidPrice(book, 300LL));     // inserted
    EXPECT_TRUE(bidsAreDescending(book));
}

TEST(OrderBook, EvictWorstAskWhenFull_DiscardOutsideWindow)
{
    OrderBook book{ SymbolId::EthUsdt };

    // Fill asks at 100, 200, ..., 2000. Sorted ascending: [100, 200, ..., 2000].
    book.applyDepthUpdate(
        makeFillUpdate(SymbolId::EthUsdt, /*isBidSide=*/false, /*priceStart=*/100LL,
                       /*priceStep=*/100LL));

    ASSERT_EQ(book.askLevelCount(), kMaxBookDepth);
    EXPECT_EQ(book.askLevel(kMaxBookDepth - 1u).priceTicks, 2000LL);  // worst ask

    // Insert price 3000 — worse than worst ask (2000 is already worst, 3000 is even worse).
    book.applyDepthUpdate(makeAskDelta(SymbolId::EthUsdt, 3000LL, 1LL));

    EXPECT_EQ(book.askLevelCount(), kMaxBookDepth);
    EXPECT_FALSE(bookHasAskPrice(book, 3000LL));
    EXPECT_TRUE(bookHasAskPrice(book, 2000LL));
}

TEST(OrderBook, EvictWorstAskWhenFull_InsertBetter_OldWorstEvicted)
{
    OrderBook book{ SymbolId::EthUsdt };

    // Fill asks at 200, 400, ..., 4000. Sorted ascending: [200, 400, ..., 4000]. Worst = 4000.
    book.applyDepthUpdate(
        makeFillUpdate(SymbolId::EthUsdt, /*isBidSide=*/false, /*priceStart=*/200LL,
                       /*priceStep=*/200LL));

    ASSERT_EQ(book.askLevelCount(), kMaxBookDepth);
    ASSERT_EQ(book.askLevel(kMaxBookDepth - 1u).priceTicks, 4000LL);

    // Insert 3700 — better than 4000, worse than 3800 → 4000 evicted.
    book.applyDepthUpdate(makeAskDelta(SymbolId::EthUsdt, 3700LL, 9LL));

    EXPECT_EQ(book.askLevelCount(), kMaxBookDepth);
    EXPECT_FALSE(bookHasAskPrice(book, 4000LL));
    EXPECT_TRUE(bookHasAskPrice(book, 3700LL));
    EXPECT_TRUE(asksAreAscending(book));
}

// ---------------------------------------------------------------------------
// Reset
// ---------------------------------------------------------------------------

TEST(OrderBook, ResetZeroesCountsAndPreservesSymbolId)
{
    OrderBook book{ SymbolId::EthBtc };
    book.applyDepthUpdate(makeBidDelta(SymbolId::EthBtc, 100LL, 5LL));
    book.applyDepthUpdate(makeAskDelta(SymbolId::EthBtc, 200LL, 3LL));
    ASSERT_EQ(book.bidLevelCount(), 1u);
    ASSERT_EQ(book.askLevelCount(), 1u);

    book.reset();

    EXPECT_EQ(book.bidLevelCount(), 0u);
    EXPECT_EQ(book.askLevelCount(), 0u);
    EXPECT_EQ(book.bestBidPriceTicks(), 0);
    EXPECT_EQ(book.bestAskPriceTicks(), 0);
    EXPECT_EQ(book.symbolId(), SymbolId::EthBtc);  // symbolId unchanged
}

TEST(OrderBook, ResetWithNewSymbolId_SymbolIdUpdated)
{
    OrderBook book{ SymbolId::BtcUsdt };
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 5000LL, 1LL));
    ASSERT_EQ(book.bidLevelCount(), 1u);

    book.reset(SymbolId::EthUsdt);

    EXPECT_EQ(book.bidLevelCount(), 0u);
    EXPECT_EQ(book.symbolId(), SymbolId::EthUsdt);
}

// ---------------------------------------------------------------------------
// Unsynchronised update guard
// ---------------------------------------------------------------------------

TEST(OrderBook, SkipsUnsynchronizedUpdate_BookUnchanged)
{
    OrderBook book{ SymbolId::BtcUsdt };
    // Prime the book with one synchronized level.
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 1000LL, 10LL));
    ASSERT_EQ(book.bidLevelCount(), 1u);

    // Unsynchronised update must be fully ignored.
    DepthUpdate unsynchronisedUpdate = makeBidDelta(SymbolId::BtcUsdt, 2000LL, 5LL);
    unsynchronisedUpdate.isSynchronized = 0u;
    book.applyDepthUpdate(unsynchronisedUpdate);

    EXPECT_EQ(book.bidLevelCount(), 1u);
    EXPECT_EQ(book.bestBidPriceTicks(), 1000LL);
}

// ---------------------------------------------------------------------------
// Multi-level delta in one DepthUpdate
// ---------------------------------------------------------------------------

TEST(OrderBook, MultiLevelDeltaInOneUpdate_AllLevelsApplied)
{
    OrderBook book{ SymbolId::BtcUsdt };

    DepthUpdate update{};
    update.symbolId       = SymbolId::BtcUsdt;
    update.isSynchronized = 1u;
    update.bidLevelCount  = 4u;
    update.askLevelCount  = 3u;
    update.bidLevels[0]   = PriceLevel{ 400LL, 1LL };
    update.bidLevels[1]   = PriceLevel{ 200LL, 1LL };
    update.bidLevels[2]   = PriceLevel{ 300LL, 1LL };
    update.bidLevels[3]   = PriceLevel{ 100LL, 1LL };
    update.askLevels[0]   = PriceLevel{ 600LL, 1LL };
    update.askLevels[1]   = PriceLevel{ 500LL, 1LL };
    update.askLevels[2]   = PriceLevel{ 700LL, 1LL };
    book.applyDepthUpdate(update);

    ASSERT_EQ(book.bidLevelCount(), 4u);
    ASSERT_EQ(book.askLevelCount(), 3u);
    EXPECT_TRUE(bidsAreDescending(book));
    EXPECT_TRUE(asksAreAscending(book));
    EXPECT_EQ(book.bestBidPriceTicks(), 400LL);
    EXPECT_EQ(book.bestAskPriceTicks(), 500LL);
}

// ===========================================================================
// Sub-Phase 2.2 — ThreeSymbolBook
// ===========================================================================

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

TEST(ThreeSymbolBook, AllBooksEmptyOnConstruction)
{
    ThreeSymbolBook tripleBook;

    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::BtcUsdt).bidLevelCount(), 0u);
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::EthUsdt).bidLevelCount(), 0u);
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::EthBtc).bidLevelCount(),  0u);

    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::BtcUsdt).symbolId(), SymbolId::BtcUsdt);
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::EthUsdt).symbolId(), SymbolId::EthUsdt);
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::EthBtc).symbolId(),  SymbolId::EthBtc);
}

// ---------------------------------------------------------------------------
// Routing — updates go to the correct sub-book
// ---------------------------------------------------------------------------

TEST(ThreeSymbolBook, RoutesToCorrectBook_NoContamination)
{
    ThreeSymbolBook tripleBook;

    // Send one BtcUsdt bid and one EthBtc ask.
    tripleBook.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 5'000'000LL, 100LL));
    tripleBook.applyDepthUpdate(makeAskDelta(SymbolId::EthBtc,  66'600LL,    50LL));

    // BtcUsdt book received the bid.
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::BtcUsdt).bidLevelCount(), 1u);
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::BtcUsdt).bestBidPriceTicks(), 5'000'000LL);

    // EthBtc book received the ask.
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::EthBtc).askLevelCount(), 1u);
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::EthBtc).bestAskPriceTicks(), 66'600LL);

    // EthUsdt book must be completely untouched.
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::EthUsdt).bidLevelCount(), 0u);
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::EthUsdt).askLevelCount(), 0u);
}

TEST(ThreeSymbolBook, AllThreeSymbolsReceiveIndependentUpdates)
{
    ThreeSymbolBook tripleBook;

    tripleBook.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 6'000'000LL, 10LL));
    tripleBook.applyDepthUpdate(makeBidDelta(SymbolId::EthUsdt, 400'000LL,   20LL));
    tripleBook.applyDepthUpdate(makeBidDelta(SymbolId::EthBtc,  66'000LL,    30LL));

    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::BtcUsdt).bidLevelCount(), 1u);
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::EthUsdt).bidLevelCount(), 1u);
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::EthBtc).bidLevelCount(),  1u);

    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::BtcUsdt).bestBidPriceTicks(), 6'000'000LL);
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::EthUsdt).bestBidPriceTicks(), 400'000LL);
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::EthBtc).bestBidPriceTicks(),  66'000LL);
}

// ---------------------------------------------------------------------------
// resetAll
// ---------------------------------------------------------------------------

TEST(ThreeSymbolBook, ResetAll_ZeroesAllBooksAndPreservesSymbolIds)
{
    ThreeSymbolBook tripleBook;

    tripleBook.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 100LL, 1LL));
    tripleBook.applyDepthUpdate(makeBidDelta(SymbolId::EthUsdt, 200LL, 1LL));
    tripleBook.applyDepthUpdate(makeAskDelta(SymbolId::EthBtc,  300LL, 1LL));

    tripleBook.resetAll();

    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::BtcUsdt).bidLevelCount(), 0u);
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::EthUsdt).bidLevelCount(), 0u);
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::EthBtc).askLevelCount(),  0u);

    // symbolIds must be preserved through resetAll.
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::BtcUsdt).symbolId(), SymbolId::BtcUsdt);
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::EthUsdt).symbolId(), SymbolId::EthUsdt);
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::EthBtc).symbolId(),  SymbolId::EthBtc);
}

// ---------------------------------------------------------------------------
// bookForSymbol const correctness
// ---------------------------------------------------------------------------

TEST(ThreeSymbolBook, BookForSymbol_ConstAndMutableAccessReturnSameState)
{
    ThreeSymbolBook tripleBook;
    tripleBook.applyDepthUpdate(makeBidDelta(SymbolId::EthUsdt, 3500LL, 42LL));

    const ThreeSymbolBook& constTripleBook = tripleBook;

    // Mutable and const paths must observe the same state.
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::EthUsdt).bestBidPriceTicks(),
              constTripleBook.bookForSymbol(SymbolId::EthUsdt).bestBidPriceTicks());
    EXPECT_EQ(tripleBook.bookForSymbol(SymbolId::EthUsdt).bidLevelCount(),
              constTripleBook.bookForSymbol(SymbolId::EthUsdt).bidLevelCount());
}

// ===========================================================================
// Sub-Phase 2.3 — BookChecksum
// ===========================================================================

TEST(BookChecksum, EmptyBookProducesZeroChecksum)
{
    OrderBook book{ SymbolId::BtcUsdt };
    const BookChecksum checksum = computeChecksum(book);

    EXPECT_EQ(checksum.bidWeightedSum, 0);
    EXPECT_EQ(checksum.askWeightedSum, 0);
    EXPECT_EQ(checksum.bidLevelCount,  0u);
    EXPECT_EQ(checksum.askLevelCount,  0u);
}

TEST(BookChecksum, KnownBidWeightedSum)
{
    // bid at price 100, qty 50  → contribution = 100 × 50 = 5,000
    // bid at price 200, qty 30  → contribution = 200 × 30 = 6,000
    // expected bidWeightedSum = 11,000
    OrderBook book{ SymbolId::BtcUsdt };
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 100LL, 50LL));
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 200LL, 30LL));

    const BookChecksum checksum = computeChecksum(book);

    EXPECT_EQ(checksum.bidWeightedSum, 11'000LL);
    EXPECT_EQ(checksum.askWeightedSum, 0LL);
    EXPECT_EQ(checksum.bidLevelCount,  2u);
    EXPECT_EQ(checksum.askLevelCount,  0u);
}

TEST(BookChecksum, KnownAskWeightedSum)
{
    // ask at price 500, qty 10  → 500 × 10 = 5,000
    // ask at price 300, qty 20  → 300 × 20 = 6,000
    // expected askWeightedSum = 11,000
    OrderBook book{ SymbolId::EthUsdt };
    book.applyDepthUpdate(makeAskDelta(SymbolId::EthUsdt, 500LL, 10LL));
    book.applyDepthUpdate(makeAskDelta(SymbolId::EthUsdt, 300LL, 20LL));

    const BookChecksum checksum = computeChecksum(book);

    EXPECT_EQ(checksum.askWeightedSum, 11'000LL);
    EXPECT_EQ(checksum.bidWeightedSum, 0LL);
    EXPECT_EQ(checksum.askLevelCount,  2u);
    EXPECT_EQ(checksum.bidLevelCount,  0u);
}

TEST(BookChecksum, ChecksumChangesAfterQuantityUpdate)
{
    // Start with bid at price 1000, qty 5  → weighted = 5,000
    // Update qty to 10 → weighted should become 10,000
    OrderBook book{ SymbolId::BtcUsdt };
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 1000LL, 5LL));
    const BookChecksum before = computeChecksum(book);

    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 1000LL, 10LL));
    const BookChecksum after = computeChecksum(book);

    EXPECT_EQ(before.bidWeightedSum, 5'000LL);
    EXPECT_EQ(after.bidWeightedSum,  10'000LL);
    EXPECT_NE(before, after);
    // Level count unchanged — it was an in-place update.
    EXPECT_EQ(before.bidLevelCount, after.bidLevelCount);
}

TEST(BookChecksum, ChecksumChangesAfterDeletion)
{
    OrderBook book{ SymbolId::BtcUsdt };
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 100LL, 5LL));
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 200LL, 3LL));
    const BookChecksum before = computeChecksum(book);  // 100×5 + 200×3 = 1100

    // Delete the 100-price level.
    book.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 100LL, 0LL));
    const BookChecksum after = computeChecksum(book);   // 200×3 = 600

    EXPECT_EQ(before.bidWeightedSum, 1'100LL);
    EXPECT_EQ(after.bidWeightedSum,  600LL);
    EXPECT_EQ(before.bidLevelCount, 2u);
    EXPECT_EQ(after.bidLevelCount,  1u);
}

TEST(BookChecksum, EqualityOperator_SameContentsAreEqual)
{
    // Two independently built books with identical levels must produce equal checksums.
    OrderBook bookOne{ SymbolId::BtcUsdt };
    bookOne.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 300LL, 10LL));
    bookOne.applyDepthUpdate(makeAskDelta(SymbolId::BtcUsdt, 400LL, 5LL));

    OrderBook bookTwo{ SymbolId::BtcUsdt };
    bookTwo.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 300LL, 10LL));
    bookTwo.applyDepthUpdate(makeAskDelta(SymbolId::BtcUsdt, 400LL, 5LL));

    EXPECT_EQ(computeChecksum(bookOne), computeChecksum(bookTwo));
}

TEST(BookChecksum, EqualityOperator_DifferentContentsAreNotEqual)
{
    OrderBook bookOne{ SymbolId::BtcUsdt };
    bookOne.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 300LL, 10LL));

    OrderBook bookTwo{ SymbolId::BtcUsdt };
    bookTwo.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 300LL, 11LL));  // different qty

    EXPECT_NE(computeChecksum(bookOne), computeChecksum(bookTwo));
}

// ===========================================================================
// Sub-Phase 2.3 — CrossRateSnapshot
// ===========================================================================

TEST(CrossRateSnapshot, AllSymbolsSynchronized_FalseOnEmptyBooks)
{
    ThreeSymbolBook tripleBook;
    const CrossRateSnapshot snapshot = captureFromBook(tripleBook);
    EXPECT_FALSE(snapshot.allSymbolsSynchronized);
}

TEST(CrossRateSnapshot, AllSymbolsSynchronized_FalseWhenOneSymbolMissing)
{
    ThreeSymbolBook tripleBook;
    // Only populate BtcUsdt and EthUsdt — EthBtc has no levels.
    tripleBook.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 6'000'000LL, 10LL));
    tripleBook.applyDepthUpdate(makeAskDelta(SymbolId::BtcUsdt, 6'010'000LL, 10LL));
    tripleBook.applyDepthUpdate(makeBidDelta(SymbolId::EthUsdt, 400'000LL, 20LL));
    tripleBook.applyDepthUpdate(makeAskDelta(SymbolId::EthUsdt, 401'000LL, 20LL));

    EXPECT_FALSE(captureFromBook(tripleBook).allSymbolsSynchronized);
}

TEST(CrossRateSnapshot, AllSymbolsSynchronized_FalseWhenOneSideEmpty)
{
    ThreeSymbolBook tripleBook;
    // All three symbols have a bid, but EthBtc has no ask.
    tripleBook.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 6'000'000LL, 10LL));
    tripleBook.applyDepthUpdate(makeAskDelta(SymbolId::BtcUsdt, 6'010'000LL, 10LL));
    tripleBook.applyDepthUpdate(makeBidDelta(SymbolId::EthUsdt, 400'000LL,   20LL));
    tripleBook.applyDepthUpdate(makeAskDelta(SymbolId::EthUsdt, 401'000LL,   20LL));
    tripleBook.applyDepthUpdate(makeBidDelta(SymbolId::EthBtc,   66'000LL,    5LL));
    // No ask for EthBtc → still false.

    EXPECT_FALSE(captureFromBook(tripleBook).allSymbolsSynchronized);
}

TEST(CrossRateSnapshot, AllSymbolsSynchronized_TrueWhenAllBooksHaveBothSides)
{
    ThreeSymbolBook tripleBook;
    tripleBook.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 6'000'000LL, 10LL));
    tripleBook.applyDepthUpdate(makeAskDelta(SymbolId::BtcUsdt, 6'010'000LL, 10LL));
    tripleBook.applyDepthUpdate(makeBidDelta(SymbolId::EthUsdt, 400'000LL,   20LL));
    tripleBook.applyDepthUpdate(makeAskDelta(SymbolId::EthUsdt, 401'000LL,   20LL));
    tripleBook.applyDepthUpdate(makeBidDelta(SymbolId::EthBtc,   66'000LL,    5LL));
    tripleBook.applyDepthUpdate(makeAskDelta(SymbolId::EthBtc,   66'100LL,    5LL));

    EXPECT_TRUE(captureFromBook(tripleBook).allSymbolsSynchronized);
}

TEST(CrossRateSnapshot, CapturePopulatesAllPriceFields)
{
    ThreeSymbolBook tripleBook;
    tripleBook.applyDepthUpdate(makeBidDelta(SymbolId::BtcUsdt, 6'000'000LL, 10LL));
    tripleBook.applyDepthUpdate(makeAskDelta(SymbolId::BtcUsdt, 6'010'000LL, 11LL));
    tripleBook.applyDepthUpdate(makeBidDelta(SymbolId::EthUsdt, 400'000LL,   20LL));
    tripleBook.applyDepthUpdate(makeAskDelta(SymbolId::EthUsdt, 401'000LL,   21LL));
    tripleBook.applyDepthUpdate(makeBidDelta(SymbolId::EthBtc,   66'000LL,    5LL));
    tripleBook.applyDepthUpdate(makeAskDelta(SymbolId::EthBtc,   66'100LL,    6LL));

    const CrossRateSnapshot snapshot = captureFromBook(tripleBook);

    // Price fields must match the book's bestBid/bestAskPriceTicks.
    EXPECT_EQ(snapshot.btcUsdtBestBidPriceTicks,   6'000'000LL);
    EXPECT_EQ(snapshot.btcUsdtBestAskPriceTicks,   6'010'000LL);
    EXPECT_EQ(snapshot.btcUsdtBestBidQuantityLots, 10LL);
    EXPECT_EQ(snapshot.btcUsdtBestAskQuantityLots, 11LL);

    EXPECT_EQ(snapshot.ethUsdtBestBidPriceTicks,   400'000LL);
    EXPECT_EQ(snapshot.ethUsdtBestAskPriceTicks,   401'000LL);
    EXPECT_EQ(snapshot.ethUsdtBestBidQuantityLots, 20LL);
    EXPECT_EQ(snapshot.ethUsdtBestAskQuantityLots, 21LL);

    EXPECT_EQ(snapshot.ethBtcBestBidPriceTicks,    66'000LL);
    EXPECT_EQ(snapshot.ethBtcBestAskPriceTicks,    66'100LL);
    EXPECT_EQ(snapshot.ethBtcBestBidQuantityLots,  5LL);
    EXPECT_EQ(snapshot.ethBtcBestAskQuantityLots,  6LL);

    EXPECT_TRUE(snapshot.allSymbolsSynchronized);
}

TEST(CrossRateSnapshot, CaptureTimestampIsNonZero)
{
    ThreeSymbolBook tripleBook;
    const CrossRateSnapshot snapshot = captureFromBook(tripleBook);
    // rdtsc is a monotonically increasing hardware counter; it is never zero
    // on any real system that has been running for more than one clock cycle.
    EXPECT_GT(snapshot.captureTimestampTicks, 0u);
}

TEST(CrossRateSnapshot, TwoConsecutiveCapturesHaveNonDecreasingTimestamps)
{
    ThreeSymbolBook tripleBook;
    const CrossRateSnapshot firstSnapshot  = captureFromBook(tripleBook);
    const CrossRateSnapshot secondSnapshot = captureFromBook(tripleBook);
    // rdtsc is monotonically non-decreasing (barring CPU migration, which
    // cannot happen during a synchronous two-line sequence).
    EXPECT_GE(secondSnapshot.captureTimestampTicks,
              firstSnapshot.captureTimestampTicks);
}

// ===========================================================================
// Sub-Phase 2.6 — ReplayEngine
// ===========================================================================

// ---------------------------------------------------------------------------
// Helper: build a RawMessageRecord containing a synthetic BTCUSDT depth frame
// with the given update IDs.
// ---------------------------------------------------------------------------
static arbitrage::harness::RawMessageRecord makeBtcUsdtRecord(
    uint64_t firstUpdateId, uint64_t finalUpdateId) noexcept
{
    arbitrage::harness::RawMessageRecord record{};
    record.receiveTimestampTicks        = 0u;
    record.wallClockTimestampNanoseconds = 0;

    // Minimal valid combined-stream frame accepted by BinanceDepthParser.
    char buffer[512];
    const int written = std::snprintf(buffer, sizeof(buffer),
        R"({"stream":"btcusdt@depth@100ms","data":{"e":"depthUpdate","E":1753286400000,"s":"BTCUSDT","U":%llu,"u":%llu,"b":[["50000.00","1.00000"]],"a":[]}})",
        static_cast<unsigned long long>(firstUpdateId),
        static_cast<unsigned long long>(finalUpdateId));

    if (written > 0 &&
        static_cast<std::size_t>(written) <
            arbitrage::harness::RawMessageRecord::kMaximumRawMessageBytes)
    {
        record.messageLengthBytes = static_cast<uint32_t>(written);
        std::memcpy(record.rawMessageBytes, buffer,
                    static_cast<std::size_t>(written));
    }
    return record;
}

// Helper: write N records to a temp file; returns the file path.
// Caller is responsible for removing the file after use.
static std::string writeTempBinFile(
    const std::vector<arbitrage::harness::RawMessageRecord>& records,
    const char* filePath) noexcept
{
    std::FILE* file = std::fopen(filePath, "wb");
    if (file == nullptr)
        return {};

    for (const auto& record : records)
    {
        std::fwrite(&record, sizeof(record), 1u, file);
    }
    std::fclose(file);
    return std::string{ filePath };
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

TEST(ReplayEngine, MissingFileReturnsZeroFrames)
{
    ReplayEngine replayEngine;
    const auto result = replayEngine.replay(
        "/tmp/arbitrage_replay_nonexistent_xyzzy_test.bin");

    EXPECT_EQ(result.totalFramesReplayed,       0u);
    EXPECT_EQ(result.totalSynchronizedUpdates,  0u);
    EXPECT_EQ(result.totalGapsDetected,         0u);
    EXPECT_EQ(result.finalBtcUsdtChecksum.bidLevelCount, 0u);
}

TEST(ReplayEngine, FrameCountMatchesRecordsWritten)
{
    static constexpr uint64_t kRecordCount = 5u;
    const char* filePath = "/tmp/arbitrage_replay_frame_count_test.bin";

    std::vector<arbitrage::harness::RawMessageRecord> records;
    for (uint64_t recordIndex = 0u; recordIndex < kRecordCount; ++recordIndex)
    {
        // Sequential update IDs: [1–5], [6–10], [11–15], ...
        const uint64_t firstId = recordIndex * 5u + 1u;
        const uint64_t finalId = firstId + 4u;
        records.push_back(makeBtcUsdtRecord(firstId, finalId));
    }

    ASSERT_FALSE(writeTempBinFile(records, filePath).empty());

    ReplayEngine replayEngine;
    const auto result = replayEngine.replay(filePath);

    std::remove(filePath);

    EXPECT_EQ(result.totalFramesReplayed,      kRecordCount);
    EXPECT_EQ(result.totalSynchronizedUpdates, kRecordCount)
        << "All consecutive updates must be synchronized";
    EXPECT_EQ(result.totalGapsDetected, 0u);
}

TEST(ReplayEngine, TwoReplaysOfSameFileProduceDeterministicChecksums)
{
    const char* filePath = "/tmp/arbitrage_replay_determinism_test.bin";

    std::vector<arbitrage::harness::RawMessageRecord> records;
    // 3 consecutive BTCUSDT frames.
    records.push_back(makeBtcUsdtRecord(1000u, 1005u));
    records.push_back(makeBtcUsdtRecord(1006u, 1010u));
    records.push_back(makeBtcUsdtRecord(1011u, 1015u));

    ASSERT_FALSE(writeTempBinFile(records, filePath).empty());

    ReplayEngine replayEngine;
    const auto firstResult  = replayEngine.replay(filePath);
    const auto secondResult = replayEngine.replay(filePath);

    std::remove(filePath);

    EXPECT_EQ(firstResult.totalFramesReplayed,       secondResult.totalFramesReplayed);
    EXPECT_EQ(firstResult.totalSynchronizedUpdates,  secondResult.totalSynchronizedUpdates);
    EXPECT_EQ(firstResult.totalGapsDetected,         secondResult.totalGapsDetected);
    EXPECT_EQ(firstResult.finalBtcUsdtChecksum,      secondResult.finalBtcUsdtChecksum);
    EXPECT_EQ(firstResult.finalEthUsdtChecksum,      secondResult.finalEthUsdtChecksum);
    EXPECT_EQ(firstResult.finalEthBtcChecksum,       secondResult.finalEthBtcChecksum);
}

TEST(ReplayEngine, GapInSequenceIsDetected)
{
    const char* filePath = "/tmp/arbitrage_replay_gap_test.bin";

    std::vector<arbitrage::harness::RawMessageRecord> records;
    records.push_back(makeBtcUsdtRecord(1000u, 1005u));   // sync (first)
    records.push_back(makeBtcUsdtRecord(1006u, 1010u));   // sync (consecutive)
    records.push_back(makeBtcUsdtRecord(1020u, 1025u));   // GAP (1020 > 1010+1)
    records.push_back(makeBtcUsdtRecord(1026u, 1030u));   // sync (first after reset)

    ASSERT_FALSE(writeTempBinFile(records, filePath).empty());

    ReplayEngine replayEngine;
    const auto result = replayEngine.replay(filePath);

    std::remove(filePath);

    EXPECT_EQ(result.totalFramesReplayed,      4u);
    EXPECT_EQ(result.totalSynchronizedUpdates, 3u);   // frames 1, 2, 4
    EXPECT_EQ(result.totalGapsDetected,        1u);   // frame 3
}

TEST(ReplayEngine, TruncatedFileDoesNotCrash)
{
    const char* filePath = "/tmp/arbitrage_replay_truncated_test.bin";

    // Write one complete record followed by a partial record.
    {
        std::FILE* file = std::fopen(filePath, "wb");
        ASSERT_NE(file, nullptr);

        const auto completeRecord = makeBtcUsdtRecord(1u, 5u);
        std::fwrite(&completeRecord, sizeof(completeRecord), 1u, file);

        // Write only half a record.
        std::fwrite(&completeRecord,
                    sizeof(completeRecord) / 2u, 1u, file);
        std::fclose(file);
    }

    ReplayEngine replayEngine;
    // Must not crash; must read only the one complete record.
    const auto result = replayEngine.replay(filePath);

    std::remove(filePath);

    EXPECT_EQ(result.totalFramesReplayed,      1u);
    EXPECT_EQ(result.totalSynchronizedUpdates, 1u);
}

TEST(ReplayEngine, EmptyFileReturnsZeroFrames)
{
    const char* filePath = "/tmp/arbitrage_replay_empty_test.bin";

    {
        std::FILE* file = std::fopen(filePath, "wb");
        ASSERT_NE(file, nullptr);
        std::fclose(file);
    }

    ReplayEngine replayEngine;
    const auto result = replayEngine.replay(filePath);

    std::remove(filePath);

    EXPECT_EQ(result.totalFramesReplayed,      0u);
    EXPECT_EQ(result.totalSynchronizedUpdates, 0u);
    EXPECT_EQ(result.totalGapsDetected,        0u);
}

