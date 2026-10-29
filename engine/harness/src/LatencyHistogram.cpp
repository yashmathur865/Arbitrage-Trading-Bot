#include "harness/inc/LatencyHistogram.hpp"

#include <cassert>
#include <cstdint>
#include <mutex>

namespace arbitrage::harness {

// ---------------------------------------------------------------------------
// Construction — assigns a unique ID from the process-wide counter.
// ---------------------------------------------------------------------------

LatencyHistogram::LatencyHistogram(std::string_view histogramName)
    : histogramId_{ sNextHistogramId_.fetch_add(1u, std::memory_order_relaxed) }
    , histogramName_{ histogramName }
{}

// ---------------------------------------------------------------------------
// registerCurrentThread — cold path, fires exactly once per (thread, histogram).
//
// Cache collisions look up the existing writer identity rather than claiming another slot.
// ---------------------------------------------------------------------------

detail::HistogramWriterSlot* LatencyHistogram::registerCurrentThread() noexcept
{
    std::lock_guard<std::mutex> lock(registryMutex_);

    for (std::size_t slotIndex = 0u; slotIndex < registeredThreadCount_; ++slotIndex)
    {
        if (writerSlots_[slotIndex].writerId == detail::writerId)
            return &writerSlots_[slotIndex];
    }
    if (registeredThreadCount_ == detail::kMaxRecordingThreads)
        return nullptr;
    auto& slot = writerSlots_[registeredThreadCount_++];
    slot.writerId = detail::writerId;
    return &slot;
}

// ---------------------------------------------------------------------------
// lowerBoundOfBucketNanoseconds — cold path, called only by percentile().
//
// Fine range  (flatBucketIndex < kSubBucketCount):
//   Each bucket k holds exactly value k → lower bound = k.
//
// Coarse range (flatBucketIndex >= kSubBucketCount):
//   Recover (coarseLevelIndex, subBucketIndex) from the flat index, then:
//   lower_bound = (kSubBucketCount + subBucketIndex) << coarseLevelIndex
// ---------------------------------------------------------------------------

int64_t LatencyHistogram::lowerBoundOfBucketNanoseconds(
    std::size_t flatBucketIndex) noexcept
{
    if (flatBucketIndex < detail::kSubBucketCount)
        return static_cast<int64_t>(flatBucketIndex);

    const std::size_t temp             = flatBucketIndex - detail::kSubBucketCount;
    const std::size_t coarseLevelIndex = temp >> detail::kSubBucketBitCount;
    const std::size_t subBucketIndex   = temp &  (detail::kSubBucketCount - 1u);
    const std::size_t bitShiftAmount    = coarseLevelIndex;

    // The operands are already std::size_t (uint64_t on 64-bit), so shifting by
    // up to 58 is well-defined.  The explicit cast to uint64_t makes the intent
    // self-documenting: we unconditionally need 64-bit shift space here.
    return static_cast<int64_t>(
        static_cast<uint64_t>(detail::kSubBucketCount + subBucketIndex) << bitShiftAmount
    );
}

// ---------------------------------------------------------------------------
// percentile — telemetry thread.
//
// The total and percentile rank use the same collected buckets, not a separate counter.
// ---------------------------------------------------------------------------

NanosecondDuration LatencyHistogram::percentile(double percentileFraction) const noexcept
{
    assert(percentileFraction > 0.0 && percentileFraction <= 1.0);

    std::lock_guard<std::mutex> lock(registryMutex_);

    // Sum writer buckets into a single scratch array.
    // Stack allocation is fine here — this is the cold telemetry path.
    std::array<uint64_t, detail::kBucketCount> aggregatedBuckets{};
    uint64_t aggregatedTotalSamples = 0u;

    for (std::size_t threadIndex = 0u; threadIndex < registeredThreadCount_; ++threadIndex)
    {
        for (std::size_t bucketIndex = 0u;
             bucketIndex < detail::kBucketCount;
             ++bucketIndex)
        {
            const uint64_t count = writerSlots_[threadIndex].bucketCounts[bucketIndex].load(
                std::memory_order_relaxed);
            aggregatedBuckets[bucketIndex] += count;
            aggregatedTotalSamples += count;
        }
    }

    if (aggregatedTotalSamples == 0u)
        return NanosecondDuration{ 0 };

    const uint64_t targetAccumulatedCount = static_cast<uint64_t>(
        percentileFraction * static_cast<double>(aggregatedTotalSamples - 1u)
    ) + 1u;

    uint64_t accumulatedCount = 0u;
    for (std::size_t bucketIndex = 0u;
         bucketIndex < detail::kBucketCount;
         ++bucketIndex)
    {
        accumulatedCount += aggregatedBuckets[bucketIndex];
        if (accumulatedCount >= targetAccumulatedCount)
            return NanosecondDuration{ lowerBoundOfBucketNanoseconds(bucketIndex) };
    }

    return NanosecondDuration{ 0 };
}

// ---------------------------------------------------------------------------
// totalSampleCount — aggregates across all registered threads.
// ---------------------------------------------------------------------------

uint64_t LatencyHistogram::totalSampleCount() const noexcept
{
    std::lock_guard<std::mutex> lock(registryMutex_);

    uint64_t total = 0u;
    for (std::size_t threadIndex = 0u; threadIndex < registeredThreadCount_; ++threadIndex)
        for (const auto& bucket : writerSlots_[threadIndex].bucketCounts)
            total += bucket.load(std::memory_order_relaxed);

    return total;
}

// ---------------------------------------------------------------------------
// name
// ---------------------------------------------------------------------------

std::string_view LatencyHistogram::name() const noexcept
{
    return histogramName_;
}

// ---------------------------------------------------------------------------
// reset — not thread-safe, call only at quiescent points.
// Clears samples without recycling writer identities or invalidating their caches.
// ---------------------------------------------------------------------------

void LatencyHistogram::reset() noexcept
{
    std::lock_guard<std::mutex> lock(registryMutex_);

    for (std::size_t threadIndex = 0u; threadIndex < registeredThreadCount_; ++threadIndex)
    {
        for (auto& bucket : writerSlots_[threadIndex].bucketCounts)
            bucket.store(0u, std::memory_order_relaxed);
    }
    droppedSamples_.store(0u, std::memory_order_relaxed);
}

}  // namespace arbitrage::harness
