#include "exchange/inc/BinanceBookSynchronizer.hpp"

#include <cstring>

namespace arbitrage::exchange {

// ---------------------------------------------------------------------------
// syncStateToString
// ---------------------------------------------------------------------------

const char* syncStateToString(SyncState state) noexcept
{
    switch (state)
    {
        case SyncState::Connecting:    return "Connecting";
        case SyncState::Buffering:     return "Buffering";
        case SyncState::Synchronized:  return "Synchronized";
        case SyncState::GapDetected:   return "GapDetected";
        case SyncState::Reconnecting:  return "Reconnecting";
        case SyncState::SnapshotStale: return "SnapshotStale";
    }
    return "UnknownSyncState";
}

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

BinanceBookSynchronizer::BinanceBookSynchronizer(SymbolId symbolId) noexcept
    : symbolId_{ symbolId }
{}

// ---------------------------------------------------------------------------
// onConnected
// ---------------------------------------------------------------------------

void BinanceBookSynchronizer::onConnected() noexcept
{
    syncState_         = SyncState::Buffering;
    lastFinalUpdateId_ = 0u;
    isInitialSync_     = false;
    bufferCount_       = 0u;
    spliceReadIndex_   = 0u;
    spliceDrainEnd_    = 0u;
}

// ---------------------------------------------------------------------------
// onUpdate
// ---------------------------------------------------------------------------

bool BinanceBookSynchronizer::onUpdate(DepthUpdate& update) noexcept
{
    switch (syncState_)
    {
    case SyncState::Buffering:
        // Buffer updates while awaiting the REST snapshot.
        if (bufferCount_ >= kMaxBufferedUpdates)
        {
            // Buffer exhausted: REST snapshot is taking too long.
            // Transition immediately to SnapshotStale so the IoThread re-fetches
            // REST without waiting for the next onSnapshot() call.
            syncState_ = SyncState::SnapshotStale;
            return false;
        }
        updateBuffer_[bufferCount_++] = update;
        return false;

    case SyncState::SnapshotStale:
        // Continue buffering for the upcoming re-fetch; drop if still full.
        if (bufferCount_ < kMaxBufferedUpdates)
            updateBuffer_[bufferCount_++] = update;
        return false;

    case SyncState::Synchronized:
        if (isInitialSync_)
        {
            // Skip updates that are entirely before our snapshot window.
            if (update.finalUpdateId < lastFinalUpdateId_ + 1u)
                return false;

            // A true gap exists between the REST snapshot and the first live frame:
            // the book cannot be built correctly without missing updates.
            // Transition to SnapshotStale so the IoThread re-fetches a fresher snapshot.
            if (update.firstUpdateId > lastFinalUpdateId_ + 1u)
            {
                syncState_ = SyncState::SnapshotStale;
                return false;
            }

            // Valid splice: U ≤ lastFinalUpdateId+1 ≤ u.
            isInitialSync_        = false;
            update.isSynchronized = 1u;
            lastFinalUpdateId_    = update.finalUpdateId;
            return true;
        }

        // Normal operation: silently skip updates entirely in the past
        // (can occur with Binance @100ms batching where ranges overlap).
        if (update.finalUpdateId < lastFinalUpdateId_ + 1u)
            return false;

        // True forward gap: U is past our expected next position.
        if (update.firstUpdateId > lastFinalUpdateId_ + 1u)
        {
            syncState_ = SyncState::GapDetected;
            ++gapCount_;
            return false;
        }

        // Valid: U ≤ lastFinalUpdateId+1 ≤ u (includes @100ms batch overlap).
        update.isSynchronized = 1u;
        lastFinalUpdateId_    = update.finalUpdateId;
        return true;

    default:
        // Connecting, GapDetected, Reconnecting — not accepting updates.
        return false;
    }
}

// ---------------------------------------------------------------------------
// onSnapshot
// ---------------------------------------------------------------------------

void BinanceBookSynchronizer::onSnapshot(uint64_t snapshotLastUpdateId) noexcept
{
    if (syncState_ != SyncState::Buffering &&
        syncState_ != SyncState::SnapshotStale)
        return;

    // -----------------------------------------------------------------------
    // Walk the buffer to find the splice point.
    //
    // RFC 6455 §7.1.1 (Binance equivalent):
    //   Discard updates where u < snapshotLastUpdateId.
    //   The first valid update satisfies: U ≤ S+1  AND  u ≥ S+1.
    //   If the first un-discarded update has U > S+1, the snapshot is stale.
    // -----------------------------------------------------------------------
    std::size_t spliceIndex = kMaxBufferedUpdates;  // sentinel: not found

    for (std::size_t bufferIndex = 0u; bufferIndex < bufferCount_; ++bufferIndex)
    {
        const DepthUpdate& bufferedUpdate = updateBuffer_[bufferIndex];

        if (bufferedUpdate.finalUpdateId < snapshotLastUpdateId)
            continue;  // entirely before snapshot — discard

        // Check the relaxed splice condition for the first candidate.
        if (bufferedUpdate.firstUpdateId <= snapshotLastUpdateId + 1u &&
            bufferedUpdate.finalUpdateId >= snapshotLastUpdateId + 1u)
        {
            spliceIndex = bufferIndex;
            break;
        }

        // firstUpdateId > snapshotLastUpdateId+1 → gap between snapshot and buffer.
        if (bufferedUpdate.firstUpdateId > snapshotLastUpdateId + 1u)
        {
            syncState_ = SyncState::SnapshotStale;
            return;
        }
        // else: update partially overlaps but ends before S+1 — keep searching.
    }

    // -----------------------------------------------------------------------
    // Handle the "all updates exhausted / covered by snapshot" case.
    // The snapshot is newer than every buffered update; the splice begins at
    // the first live update that will arrive after resuming normal processing.
    // -----------------------------------------------------------------------
    if (spliceIndex == kMaxBufferedUpdates)
    {
        lastFinalUpdateId_ = snapshotLastUpdateId;
        spliceReadIndex_   = bufferCount_;
        spliceDrainEnd_    = bufferCount_;
        isInitialSync_     = true;   // first live onUpdate() uses relaxed acceptance
        syncState_         = SyncState::Synchronized;
        return;
    }

    // -----------------------------------------------------------------------
    // Validate the consecutive chain from spliceIndex to end of buffer.
    // Stamp isSynchronized=1 on every update that is applied.
    // Stop at the first gap within the buffer (unlikely, but defensive).
    // -----------------------------------------------------------------------
    lastFinalUpdateId_ = snapshotLastUpdateId;

    std::size_t drainEnd = spliceIndex;
    for (std::size_t bufferIndex = spliceIndex; bufferIndex < bufferCount_; ++bufferIndex)
    {
        DepthUpdate& bufferedUpdate = updateBuffer_[bufferIndex];

        if (bufferedUpdate.firstUpdateId > lastFinalUpdateId_ + 1u)
            break;  // intra-buffer gap — stop the validated range here

        bufferedUpdate.isSynchronized = 1u;
        lastFinalUpdateId_            = bufferedUpdate.finalUpdateId;
        drainEnd                       = bufferIndex + 1u;
    }

    spliceReadIndex_ = spliceIndex;
    spliceDrainEnd_  = drainEnd;
    isInitialSync_   = true;   // first live onUpdate() uses relaxed acceptance
    syncState_       = SyncState::Synchronized;
}

// ---------------------------------------------------------------------------
// popSplicedUpdate
// ---------------------------------------------------------------------------

bool BinanceBookSynchronizer::popSplicedUpdate(DepthUpdate& outputUpdate) noexcept
{
    if (spliceReadIndex_ >= spliceDrainEnd_)
        return false;

    outputUpdate = updateBuffer_[spliceReadIndex_++];
    return true;
}

// ---------------------------------------------------------------------------
// onDisconnected
// ---------------------------------------------------------------------------

void BinanceBookSynchronizer::onDisconnected() noexcept
{
    syncState_         = SyncState::Connecting;
    lastFinalUpdateId_ = 0u;
    isInitialSync_     = false;
    bufferCount_       = 0u;
    spliceReadIndex_   = 0u;
    spliceDrainEnd_    = 0u;
    // gapCount_ is intentionally preserved — it is a lifetime counter.
}

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------

SyncState BinanceBookSynchronizer::syncState() const noexcept
{
    return syncState_;
}

bool BinanceBookSynchronizer::isReadyToTrade() const noexcept
{
    return syncState_ == SyncState::Synchronized;
}

uint64_t BinanceBookSynchronizer::gapCount() const noexcept
{
    return gapCount_;
}

SymbolId BinanceBookSynchronizer::symbolId() const noexcept
{
    return symbolId_;
}

}  // namespace arbitrage::exchange
