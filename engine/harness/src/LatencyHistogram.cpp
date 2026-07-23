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
{
    assert(histogramId_ < detail::kMaxHistogramInstances
           && "Too many LatencyHistogram instances — raise detail::kMaxHistogramInstances");
}

// ---------------------------------------------------------------------------
// registerCurrentThread — cold path, fires exactly once per (thread, histogram).
//
// Stores a pointer to this thread's TLS slot in the histogram's registry so
// that percentile() can aggregate it later.  The mutex is only held for this
// brief append; the hot path never touches the mutex after registration.
// ---------------------------------------------------------------------------

void LatencyHistogram::registerCurrentThread() noexcept
{
    std::lock_guard<std::mutex> lock(registryMutex_);

    assert(registeredThreadCount_ < detail::kMaxRecordingThreads
           && "Too many recording threads — raise detail::kMaxRecordingThreads");

    registeredThreadData_[registeredThreadCount_++] =
        &detail::tlsPool.data[histogramId_];

    // Mark as registered in this thread's own TLS — visible only to this thread,
    // so no synchronisation needed beyond the write itself.
    detail::tlsPool.isRegistered[histogramId_] = true;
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
// Aggregates all registered thread-local snapshots into a single flat array,
// then walks the array to find the bucket that contains the target rank.
// Acquiring registryMutex_ prevents a concurrent registerCurrentThread() from
// appending to registeredThreadData_ mid-iteration.
//
// The hot thread writes plain (non-atomic) values.  A slightly stale read of
// an individual thread's TLS data is acceptable on the cold telemetry path —
// the worst case is a mildly off percentile, never a corrupt 2^63 ns value.
// ---------------------------------------------------------------------------

NanosecondDuration LatencyHistogram::percentile(double percentileFraction) const noexcept
{
    assert(percentileFraction > 0.0 && percentileFraction <= 1.0);

    std::lock_guard<std::mutex> lock(registryMutex_);

    // Sum all thread-local bucket counts into a single scratch array.
    // Stack allocation is fine here — this is the cold telemetry path.
    std::array<uint64_t, detail::kBucketCount> aggregatedBuckets{};
    uint64_t aggregatedTotalSamples = 0u;

    for (std::size_t threadIndex = 0u; threadIndex < registeredThreadCount_; ++threadIndex)
    {
        const detail::ThreadLocalBucketData* threadData =
            registeredThreadData_[threadIndex];

        aggregatedTotalSamples += threadData->totalSamples;

        for (std::size_t bucketIndex = 0u;
             bucketIndex < detail::kBucketCount;
             ++bucketIndex)
        {
            aggregatedBuckets[bucketIndex] += threadData->bucketCounts[bucketIndex];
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

    // Reached only if the TLS snapshot is inconsistent (totalSamples ahead of
    // bucket writes).  Return the last bucket's lower bound — never garbage.
    return NanosecondDuration{ lowerBoundOfBucketNanoseconds(detail::kBucketCount - 1u) };
}

// ---------------------------------------------------------------------------
// totalSampleCount — aggregates across all registered threads.
// ---------------------------------------------------------------------------

uint64_t LatencyHistogram::totalSampleCount() const noexcept
{
    std::lock_guard<std::mutex> lock(registryMutex_);

    uint64_t total = 0u;
    for (std::size_t threadIndex = 0u; threadIndex < registeredThreadCount_; ++threadIndex)
        total += registeredThreadData_[threadIndex]->totalSamples;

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
// Zeros every registered thread's bucket array and sample counter.
// ---------------------------------------------------------------------------

void LatencyHistogram::reset() noexcept
{
    std::lock_guard<std::mutex> lock(registryMutex_);

    for (std::size_t threadIndex = 0u; threadIndex < registeredThreadCount_; ++threadIndex)
    {
        detail::ThreadLocalBucketData* threadData = registeredThreadData_[threadIndex];
        threadData->bucketCounts.fill(0u);
        threadData->totalSamples = 0u;
    }
}

}  // namespace arbitrage::harness
