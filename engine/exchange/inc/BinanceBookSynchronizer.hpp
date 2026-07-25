#pragma once

// BinanceBookSynchronizer.hpp — per-symbol Binance order-book sync state machine.
//
// Implements the exact Binance diff-depth sequencing protocol:
//   1. Subscribe to WebSocket stream → Buffering (all updates queued internally).
//   2. Fetch REST snapshot → onSnapshot() splices the buffer onto the snapshot.
//   3. Synchronized → every subsequent update is gap-checked and forwarded.
//   4. Gap detected → GapDetected → IoThread reconnects.
//   5. Stale snapshot → SnapshotStale → IoThread re-fetches REST (WebSocket stays up).
//
// Threading model: all methods called from the I/O thread only.

#include "exchange/inc/BinanceTypes.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace arbitrage::exchange {

// ---------------------------------------------------------------------------
enum class SyncState : uint8_t
{
    Connecting,     // initial / after disconnect — waiting for WebSocket connection
    Buffering,      // stream connected, queuing updates while REST snapshot is in-flight
    Synchronized,   // splice applied, gap-checking passing, updates forwarded
    GapDetected,    // U != lastFinalUpdateId+1 — IoThread must disconnect and reconnect
    Reconnecting,   // transitional — IoThread is tearing down before a new attempt
    SnapshotStale,  // no valid splice point found — re-fetch REST (keep WebSocket)
};

[[nodiscard]] const char* syncStateToString(SyncState state) noexcept;

// ---------------------------------------------------------------------------
class BinanceBookSynchronizer
{
    // Maximum updates held in the internal buffer while awaiting the REST snapshot.
    // Binance @100ms → ≤10 updates/s per symbol; 64 entries cover ~6 seconds.
    static constexpr std::size_t kMaxBufferedUpdates = 64u;

    SymbolId   symbolId_;
    SyncState  syncState_{ SyncState::Connecting };

    uint64_t   lastFinalUpdateId_{ 0u };
    uint64_t   gapCount_{ 0u };

    // Set by onSnapshot() on every successful sync; cleared by the first accepted
    // live onUpdate().  While true, onUpdate() in Synchronized state uses a relaxed
    // acceptance criterion (U >= lastFinalUpdateId+1 rather than strict ==) to bridge
    // any sequence numbers that arrived between the REST snapshot and the first live
    // frame read by the I/O thread.  This handles the inherent stale-snapshot window
    // that occurs when the REST call is made before the main receive loop starts.
    bool       isInitialSync_{ false };

    // Buffer for updates received while in Buffering/SnapshotStale state.
    std::array<DepthUpdate, kMaxBufferedUpdates> updateBuffer_{};
    std::size_t bufferCount_{ 0u };

    // After onSnapshot() succeeds: range [spliceReadIndex_, spliceDrainEnd_) holds
    // the stamped updates that the IoThread must pop and push to the hot ring.
    std::size_t spliceReadIndex_{ 0u };
    std::size_t spliceDrainEnd_{ 0u };

public:
    explicit BinanceBookSynchronizer(SymbolId symbolId) noexcept;

    BinanceBookSynchronizer(const BinanceBookSynchronizer&)            = delete;
    BinanceBookSynchronizer& operator=(const BinanceBookSynchronizer&) = delete;

    // -----------------------------------------------------------------------
    // onConnected — call when the WebSocket connection is established.
    // Transitions to Buffering and clears the internal buffer.
    // -----------------------------------------------------------------------
    void onConnected() noexcept;

    // -----------------------------------------------------------------------
    // onUpdate — call for every inbound DepthUpdate on the I/O thread.
    //
    // Buffering/SnapshotStale: stores the update in the buffer, returns false.
    // Synchronized: verifies U == lastFinalUpdateId+1.
    //   • Match:  stamps isSynchronized=1, advances lastFinalUpdateId, returns true.
    //   • Mismatch: transitions to GapDetected, increments gapCount, returns false.
    // All other states: returns false immediately (no side effects).
    // -----------------------------------------------------------------------
    [[nodiscard]] bool onUpdate(DepthUpdate& update) noexcept;

    // -----------------------------------------------------------------------
    // onSnapshot — call after the REST depth snapshot has been fetched.
    // snapshotLastUpdateId = response["lastUpdateId"].
    //
    // Implements the Binance splice algorithm:
    //   • Discards buffered updates where u < snapshotLastUpdateId.
    //   • Finds the first update satisfying U ≤ S+1 AND u ≥ S+1 (splice point).
    //   • If found: validates the consecutive chain, sets lastFinalUpdateId to the
    //     final u in the chain, transitions to Synchronized.
    //   • If no valid splice point: transitions to SnapshotStale so the IoThread
    //     can re-fetch REST WITHOUT disconnecting the WebSocket.
    //
    // Valid in: Buffering, SnapshotStale.
    // -----------------------------------------------------------------------
    void onSnapshot(uint64_t snapshotLastUpdateId) noexcept;

    // -----------------------------------------------------------------------
    // popSplicedUpdate — after onSnapshot() transitions to Synchronized, call
    // repeatedly to drain the buffered updates that were validated during the
    // splice.  Returns false when all buffered updates have been drained.
    //
    // The caller (IoThread) must push each popped update to the hot ring.
    // -----------------------------------------------------------------------
    [[nodiscard]] bool popSplicedUpdate(DepthUpdate& outputUpdate) noexcept;

    // -----------------------------------------------------------------------
    // onDisconnected — call on any network error or forced reconnect.
    // Resets to Connecting state, clears the buffer.
    // gapCount is preserved across reconnects (it is a lifetime counter).
    // -----------------------------------------------------------------------
    void onDisconnected() noexcept;

    [[nodiscard]] SyncState syncState()      const noexcept;
    [[nodiscard]] bool      isReadyToTrade() const noexcept;
    [[nodiscard]] uint64_t  gapCount()       const noexcept;
    [[nodiscard]] SymbolId  symbolId()       const noexcept;
};

}  // namespace arbitrage::exchange
