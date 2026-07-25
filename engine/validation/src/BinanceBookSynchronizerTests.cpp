#include <gtest/gtest.h>

#include "exchange/inc/BinanceBookSynchronizer.hpp"

#include <cstring>

// BinanceBookSynchronizerTests.cpp — validates the Binance sync state machine.
// All tests are offline (no network required).

using arbitrage::exchange::BinanceBookSynchronizer;
using arbitrage::exchange::DepthUpdate;
using arbitrage::exchange::SymbolId;
using arbitrage::exchange::SyncState;
using arbitrage::exchange::syncStateToString;

// ---------------------------------------------------------------------------
// Helper: build a minimal DepthUpdate with just the sequence IDs set.
// ---------------------------------------------------------------------------
static DepthUpdate makeUpdate(uint64_t firstUpdateId, uint64_t finalUpdateId) noexcept
{
    DepthUpdate update{};
    update.firstUpdateId = firstUpdateId;
    update.finalUpdateId = finalUpdateId;
    return update;
}

// ---------------------------------------------------------------------------

TEST(BinanceBookSynchronizer, InitialStateIsConnecting)
{
    BinanceBookSynchronizer synchronizer{ SymbolId::BtcUsdt };
    EXPECT_EQ(synchronizer.syncState(), SyncState::Connecting);
    EXPECT_FALSE(synchronizer.isReadyToTrade());
    EXPECT_EQ(synchronizer.gapCount(), 0u);
}

TEST(BinanceBookSynchronizer, OnConnectedTransitionsToBuffering)
{
    BinanceBookSynchronizer synchronizer{ SymbolId::BtcUsdt };
    synchronizer.onConnected();
    EXPECT_EQ(synchronizer.syncState(), SyncState::Buffering);
    EXPECT_FALSE(synchronizer.isReadyToTrade());
}

TEST(BinanceBookSynchronizer, UpdatesAreBufferedAndNotForwardedWhileBuffering)
{
    BinanceBookSynchronizer synchronizer{ SymbolId::BtcUsdt };
    synchronizer.onConnected();

    auto update1 = makeUpdate(1u, 5u);
    auto update2 = makeUpdate(6u, 10u);

    EXPECT_FALSE(synchronizer.onUpdate(update1));
    EXPECT_FALSE(synchronizer.onUpdate(update2));
    EXPECT_EQ(synchronizer.syncState(), SyncState::Buffering);
}

TEST(BinanceBookSynchronizer, NormalSyncCycle)
{
    // Simulate the canonical Binance sync flow:
    //   Buffer 3 updates → snapshot(8) splices at update 2 ([U:6,u:10])
    //   → then [U:11,u:15] is also in the validated range
    //   → pop both spliced updates → next live update accepted
    BinanceBookSynchronizer synchronizer{ SymbolId::BtcUsdt };
    synchronizer.onConnected();

    auto update1 = makeUpdate(1u,  5u);   // u=5  < snapshot(8) → discarded
    auto update2 = makeUpdate(6u,  10u);  // splice: U=6≤9, u=10≥9
    auto update3 = makeUpdate(11u, 15u);  // consecutive after splice

    EXPECT_FALSE(synchronizer.onUpdate(update1));
    EXPECT_FALSE(synchronizer.onUpdate(update2));
    EXPECT_FALSE(synchronizer.onUpdate(update3));

    synchronizer.onSnapshot(8u);  // snapshotLastUpdateId = 8

    ASSERT_EQ(synchronizer.syncState(), SyncState::Synchronized)
        << syncStateToString(synchronizer.syncState());

    // Drain spliced updates (update2 and update3 are stamped isSynchronized=1)
    DepthUpdate out{};
    ASSERT_TRUE(synchronizer.popSplicedUpdate(out));
    EXPECT_EQ(out.firstUpdateId, 6u);
    EXPECT_EQ(out.finalUpdateId, 10u);
    EXPECT_EQ(out.isSynchronized, 1u);

    ASSERT_TRUE(synchronizer.popSplicedUpdate(out));
    EXPECT_EQ(out.firstUpdateId, 11u);
    EXPECT_EQ(out.finalUpdateId, 15u);
    EXPECT_EQ(out.isSynchronized, 1u);

    EXPECT_FALSE(synchronizer.popSplicedUpdate(out));

    // Live updates from here on
    auto liveUpdate = makeUpdate(16u, 20u);
    EXPECT_TRUE(synchronizer.onUpdate(liveUpdate));
    EXPECT_EQ(liveUpdate.isSynchronized, 1u);
    EXPECT_TRUE(synchronizer.isReadyToTrade());
}

TEST(BinanceBookSynchronizer, SnapshotCoversAllBufferedUpdates)
{
    // All buffered updates have u ≤ snapshotLastUpdateId — no spliced updates.
    // Synchronizer sets lastFinalUpdateId=snapshot and waits for the first live frame.
    BinanceBookSynchronizer synchronizer{ SymbolId::EthUsdt };
    synchronizer.onConnected();

    auto update = makeUpdate(1u, 10u);
    EXPECT_FALSE(synchronizer.onUpdate(update));

    synchronizer.onSnapshot(10u);

    ASSERT_EQ(synchronizer.syncState(), SyncState::Synchronized);

    // No spliced updates to drain
    DepthUpdate out{};
    EXPECT_FALSE(synchronizer.popSplicedUpdate(out));

    // First live update with U=11 is accepted
    auto liveUpdate = makeUpdate(11u, 15u);
    EXPECT_TRUE(synchronizer.onUpdate(liveUpdate));
    EXPECT_EQ(liveUpdate.isSynchronized, 1u);
}

TEST(BinanceBookSynchronizer, StaleSnapshotTransitionsToSnapshotStale)
{
    // Buffered update starts AFTER snapshot+1 → gap → SnapshotStale.
    BinanceBookSynchronizer synchronizer{ SymbolId::EthBtc };
    synchronizer.onConnected();

    auto update = makeUpdate(100u, 200u);
    EXPECT_FALSE(synchronizer.onUpdate(update));  // buffered while in Buffering

    synchronizer.onSnapshot(50u);  // firstUpdate.U=100 > 51

    EXPECT_EQ(synchronizer.syncState(), SyncState::SnapshotStale)
        << "Expected SnapshotStale when first buffered U > snapshotLastUpdateId+1";
}

TEST(BinanceBookSynchronizer, StaleSnapshotRetrySucceeds)
{
    // First snapshot too old → SnapshotStale.
    // New buffered update arrives while in SnapshotStale.
    // Re-fetch REST → second onSnapshot() finds a valid splice.
    BinanceBookSynchronizer synchronizer{ SymbolId::BtcUsdt };
    synchronizer.onConnected();

    auto buffered1 = makeUpdate(100u, 200u);
    static_cast<void>(synchronizer.onUpdate(buffered1));  // buffered while in Buffering

    synchronizer.onSnapshot(50u);
    ASSERT_EQ(synchronizer.syncState(), SyncState::SnapshotStale);

    // Another update arrives while we are in SnapshotStale (still buffered).
    auto buffered2 = makeUpdate(201u, 300u);
    static_cast<void>(synchronizer.onUpdate(buffered2));

    // Re-fetch REST with a newer snapshot (covers update 1, splices update 2).
    synchronizer.onSnapshot(200u);

    ASSERT_EQ(synchronizer.syncState(), SyncState::Synchronized)
        << syncStateToString(synchronizer.syncState());

    DepthUpdate out{};
    ASSERT_TRUE(synchronizer.popSplicedUpdate(out));
    EXPECT_EQ(out.firstUpdateId, 201u);
    EXPECT_EQ(out.finalUpdateId, 300u);
    EXPECT_EQ(out.isSynchronized, 1u);

    EXPECT_FALSE(synchronizer.popSplicedUpdate(out));
}

TEST(BinanceBookSynchronizer, GapDetectedOnNonConsecutiveUpdate)
{
    BinanceBookSynchronizer synchronizer{ SymbolId::BtcUsdt };
    synchronizer.onConnected();
    synchronizer.onSnapshot(0u);  // empty buffer → Synchronized with lastFinalUpdateId=0

    ASSERT_EQ(synchronizer.syncState(), SyncState::Synchronized);

    auto update1 = makeUpdate(1u, 5u);
    EXPECT_TRUE(synchronizer.onUpdate(update1));

    // Skip U=6..10 — gap!
    auto update3 = makeUpdate(15u, 20u);
    EXPECT_FALSE(synchronizer.onUpdate(update3));
    EXPECT_EQ(synchronizer.syncState(), SyncState::GapDetected);
    EXPECT_EQ(synchronizer.gapCount(), 1u);
}

TEST(BinanceBookSynchronizer, GapCountPersistsAcrossReconnects)
{
    BinanceBookSynchronizer synchronizer{ SymbolId::BtcUsdt };
    synchronizer.onConnected();
    synchronizer.onSnapshot(0u);

    auto update1b = makeUpdate(1u, 5u);
    EXPECT_TRUE(synchronizer.onUpdate(update1b));
    auto gapUpdate = makeUpdate(15u, 20u);
    EXPECT_FALSE(synchronizer.onUpdate(gapUpdate));
    EXPECT_EQ(synchronizer.syncState(), SyncState::GapDetected);
    EXPECT_EQ(synchronizer.gapCount(), 1u);

    // Reconnect and cause another gap
    synchronizer.onDisconnected();
    synchronizer.onConnected();
    synchronizer.onSnapshot(0u);
    auto update2a = makeUpdate(1u, 5u);
    static_cast<void>(synchronizer.onUpdate(update2a));
    auto update2b = makeUpdate(20u, 25u);  // another gap
    static_cast<void>(synchronizer.onUpdate(update2b));
    EXPECT_EQ(synchronizer.gapCount(), 2u);
}

TEST(BinanceBookSynchronizer, OnDisconnectedResetsToConnecting)
{
    BinanceBookSynchronizer synchronizer{ SymbolId::BtcUsdt };
    synchronizer.onConnected();
    synchronizer.onSnapshot(0u);

    ASSERT_EQ(synchronizer.syncState(), SyncState::Synchronized);

    synchronizer.onDisconnected();
    EXPECT_EQ(synchronizer.syncState(), SyncState::Connecting);
    EXPECT_FALSE(synchronizer.isReadyToTrade());
}

TEST(BinanceBookSynchronizer, SyncStateToStringCoversAllEnumerators)
{
    const SyncState states[] = {
        SyncState::Connecting, SyncState::Buffering, SyncState::Synchronized,
        SyncState::GapDetected, SyncState::Reconnecting, SyncState::SnapshotStale,
    };
    for (const SyncState state : states)
    {
        const char* label = syncStateToString(state);
        EXPECT_NE(label, nullptr);
        EXPECT_GT(std::strlen(label), 0u);
    }
}

// ---------------------------------------------------------------------------
// New tests for the three edge-case fixes
// ---------------------------------------------------------------------------

TEST(BinanceBookSynchronizer, BufferOverflowTransitionsToSnapshotStale)
{
    // When all 64 buffer slots are filled before onSnapshot() runs, the state
    // machine must transition to SnapshotStale so the IoThread re-fetches REST.
    BinanceBookSynchronizer synchronizer{ SymbolId::BtcUsdt };
    synchronizer.onConnected();

    // Push 64 updates to fill the buffer completely.
    for (uint64_t updateIndex = 0u; updateIndex < 64u; ++updateIndex)
    {
        auto update = makeUpdate(updateIndex * 10u + 1u, updateIndex * 10u + 10u);
        static_cast<void>(synchronizer.onUpdate(update));
    }
    EXPECT_EQ(synchronizer.syncState(), SyncState::Buffering)
        << "Buffer exactly full — still Buffering";

    // The 65th update overflows and must trigger SnapshotStale.
    auto overflowUpdate = makeUpdate(641u, 650u);
    EXPECT_FALSE(synchronizer.onUpdate(overflowUpdate));
    EXPECT_EQ(synchronizer.syncState(), SyncState::SnapshotStale)
        << "Buffer overflow must transition to SnapshotStale";
}

TEST(BinanceBookSynchronizer, OverlappingBatchUpdateIsAcceptedNotFalseGap)
{
    // Binance @100ms batches can have U < lastFinalUpdateId+1 (range overlap).
    // The old strict check would falsely fire GapDetected; this test verifies
    // the correct skip/accept behaviour.
    BinanceBookSynchronizer synchronizer{ SymbolId::BtcUsdt };
    synchronizer.onConnected();
    synchronizer.onSnapshot(0u);  // empty buffer → Synchronized, lastFinalUpdateId=0

    auto firstUpdate = makeUpdate(1u, 10u);
    ASSERT_TRUE(synchronizer.onUpdate(firstUpdate));  // lastFinalUpdateId = 10

    // Overlapping update: U=8, u=15.  U < 11 (expected next), u >= 11.
    // Must be accepted — not a gap.
    auto overlapUpdate = makeUpdate(8u, 15u);
    EXPECT_TRUE(synchronizer.onUpdate(overlapUpdate))
        << "Overlapping @100ms batch must be accepted, not treated as GapDetected";
    EXPECT_EQ(synchronizer.syncState(), SyncState::Synchronized);

    // Entirely old update: U=5, u=9.  u < 11 → skip (not GapDetected).
    auto oldUpdate = makeUpdate(5u, 9u);
    EXPECT_FALSE(synchronizer.onUpdate(oldUpdate))
        << "Entirely-old update must be silently skipped";
    EXPECT_EQ(synchronizer.syncState(), SyncState::Synchronized)
        << "Skipping old update must not change state";
}

TEST(BinanceBookSynchronizer, InitialSyncTrueGapTransitionsToSnapshotStale)
{
    // During isInitialSync_, if the first live frame has a true forward gap
    // (U > lastFinalUpdateId+1), the book would be corrupted.
    // The synchronizer must detect this and transition to SnapshotStale.
    BinanceBookSynchronizer synchronizer{ SymbolId::BtcUsdt };
    synchronizer.onConnected();
    synchronizer.onSnapshot(100u);  // empty buffer → Synchronized, lastFinalUpdateId=100

    // First live update has U=105 > 101 — true gap, not an overlap.
    auto gapUpdate = makeUpdate(105u, 110u);
    EXPECT_FALSE(synchronizer.onUpdate(gapUpdate));
    EXPECT_EQ(synchronizer.syncState(), SyncState::SnapshotStale)
        << "True gap during isInitialSync_ must trigger SnapshotStale, not corrupt the book";
}

TEST(BinanceBookSynchronizer, InitialSyncOldUpdateIsSkipped)
{
    // During isInitialSync_, updates entirely before the snapshot window
    // must be silently skipped (u < lastFinalUpdateId+1).
    BinanceBookSynchronizer synchronizer{ SymbolId::BtcUsdt };
    synchronizer.onConnected();
    synchronizer.onSnapshot(100u);

    // Update ends at u=99, which is before our snapshot (lastFinalUpdateId=100).
    auto oldUpdate = makeUpdate(90u, 99u);
    EXPECT_FALSE(synchronizer.onUpdate(oldUpdate));
    EXPECT_EQ(synchronizer.syncState(), SyncState::Synchronized)
        << "Old update during isInitialSync_ must be skipped without state change";

    // Valid continuation: U=99 <= 101, u=110 >= 101 → accepted.
    auto validUpdate = makeUpdate(99u, 110u);
    EXPECT_TRUE(synchronizer.onUpdate(validUpdate));
    EXPECT_EQ(synchronizer.syncState(), SyncState::Synchronized);
}
