#include "harness/inc/LatencyHistogram.hpp"

#include <cassert>
#include <cstdint>

namespace arbitrage::harness {

namespace {

// Lower bound of a bucket — what the telemetry reports as the percentile estimate.
// Bucket 0: 0 ns. Bucket k: 2^(k-1) ns for k >= 1.
[[nodiscard]] int64_t lowerBoundOfBucketNanoseconds(std::size_t bucketIndex) noexcept
{
    if (bucketIndex == 0)
        return 0;
    return static_cast<int64_t>(1LL << (static_cast<int>(bucketIndex) - 1));
}

}  // namespace

LatencyHistogram::LatencyHistogram(std::string_view histogramName)
    : histogramName_{ histogramName }
{}

NanosecondDuration LatencyHistogram::percentile(double percentileFraction) const noexcept
{
    assert(percentileFraction > 0.0 && percentileFraction <= 1.0);

    const uint64_t totalSamples = totalSampleCount_.load(std::memory_order_relaxed);
    if (totalSamples == 0)
        return NanosecondDuration{ 0 };

    const uint64_t targetAccumulatedCount = static_cast<uint64_t>(
        percentileFraction * static_cast<double>(totalSamples - 1u)
    ) + 1u;

    uint64_t accumulatedCount = 0;
    for (std::size_t bucketIndex = 0; bucketIndex < kBucketCount; ++bucketIndex)
    {
        accumulatedCount += buckets_[bucketIndex].load(std::memory_order_relaxed);
        if (accumulatedCount >= targetAccumulatedCount)
            return NanosecondDuration{ lowerBoundOfBucketNanoseconds(bucketIndex) };
    }

    return NanosecondDuration{ lowerBoundOfBucketNanoseconds(kBucketCount - 1u) };
}

uint64_t LatencyHistogram::totalSampleCount() const noexcept
{
    return totalSampleCount_.load(std::memory_order_relaxed);
}

std::string_view LatencyHistogram::name() const noexcept
{
    return histogramName_;
}

void LatencyHistogram::reset() noexcept
{
    for (auto& bucket : buckets_)
        bucket.store(0u, std::memory_order_relaxed);
    totalSampleCount_.store(0u, std::memory_order_relaxed);
}

}  // namespace arbitrage::harness
