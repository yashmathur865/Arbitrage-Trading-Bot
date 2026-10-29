#include <gtest/gtest.h>
#include "harness/inc/LatencyHistogram.hpp"

#include <array>
#include <atomic>
#include <barrier>
#include <memory>
#include <optional>
#include <thread>

// LatencyHistogramTests.cpp — validates bucket mapping, percentile accuracy,
// bimodal tail detection, monotonicity, and reset behaviour.
//
// Bucket mapping reference (HDR sub-bucket design, kSubBucketBitCount = 4):
//   Fine range (0–15 ns): 1 ns resolution, bucket index == value.
//   Coarse range: each power-of-two band is split into 16 linear sub-buckets.
//
//   0 ns         → bucket   0, lower bound         0 ns
//   1 ns         → bucket   1, lower bound         1 ns
//   100 ns       → bucket  57, lower bound       100 ns  (4 ns sub-bucket width)
//   1,000 ns     → bucket 111, lower bound       992 ns  (32 ns sub-bucket width)
//   10,000 ns    → bucket 163, lower bound     9,728 ns  (512 ns sub-bucket width)
//   1,000,000 ns → bucket 270, lower bound   983,040 ns  (32768 ns sub-bucket width)

using arbitrage::harness::LatencyHistogram;
using arbitrage::harness::NanosecondDuration;

TEST(LatencyHistogram, ConcurrentReadersAndWritersKeepValidPercentiles)
{
    LatencyHistogram histogram{ "concurrent" };
    constexpr std::size_t kWriterCount = 3u;
    constexpr uint64_t kSamplesPerWriter = 100'000u;
    std::barrier startGate{ static_cast<std::ptrdiff_t>(kWriterCount + 1u) };
    std::atomic<std::size_t> remainingWriters{ kWriterCount };
    std::array<std::thread, kWriterCount> writers;

    for (auto& writer : writers)
    {
        writer = std::thread([&]()
        {
            startGate.arrive_and_wait();
            for (uint64_t sampleIndex = 0u; sampleIndex < kSamplesPerWriter; ++sampleIndex)
                histogram.recordSample(NanosecondDuration{ 1'000 });
            remainingWriters.fetch_sub(1u, std::memory_order_release);
        });
    }
    startGate.arrive_and_wait();
    do
    {
        const int64_t percentile = histogram.p99().nanoseconds;
        EXPECT_TRUE(percentile == 0 || percentile == 992);
        EXPECT_LE(histogram.totalSampleCount(), kWriterCount * kSamplesPerWriter);
    } while (remainingWriters.load(std::memory_order_acquire) != 0u);

    for (auto& writer : writers)
        writer.join();
    EXPECT_EQ(histogram.totalSampleCount(), kWriterCount * kSamplesPerWriter);
    EXPECT_EQ(histogram.p99().nanoseconds, 992);
    EXPECT_EQ(histogram.droppedSampleCount(), 0u);
}

TEST(LatencyHistogram, SamplesSurviveWriterExitAndCanBeReset)
{
    LatencyHistogram histogram{ "exited_writer" };
    std::thread writer([&]()
    {
        histogram.recordSample(NanosecondDuration{ 1'000 });
        histogram.recordSample(NanosecondDuration{ 1'000'000 });
    });
    writer.join();

    EXPECT_EQ(histogram.totalSampleCount(), 2u);
    EXPECT_EQ(histogram.percentile(1.0).nanoseconds, 983'040);
    histogram.reset();
    EXPECT_EQ(histogram.totalSampleCount(), 0u);
    EXPECT_EQ(histogram.p99().nanoseconds, 0);
    histogram.recordSample(NanosecondDuration{ 1'000 });
    EXPECT_EQ(histogram.totalSampleCount(), 1u);
}

TEST(LatencyHistogram, ExcessLifetimeWritersDropSamplesWithoutOverrunningSlots)
{
    LatencyHistogram histogram{ "writer_limit" };
    for (std::size_t writerIndex = 0u;
         writerIndex < arbitrage::harness::detail::kMaxRecordingThreads + 1u; ++writerIndex)
    {
        std::thread writer([&]()
        {
            histogram.recordSample(NanosecondDuration{ 1'000 });
            histogram.recordSample(NanosecondDuration{ 1'000 });
        });
        writer.join();
    }
    EXPECT_EQ(histogram.totalSampleCount(),
              2u * arbitrage::harness::detail::kMaxRecordingThreads);
    EXPECT_EQ(histogram.droppedSampleCount(), 2u);
    histogram.reset();
    EXPECT_EQ(histogram.droppedSampleCount(), 0u);
}

TEST(LatencyHistogram, CacheCollisionsReuseExistingWriterSlots)
{
    constexpr std::size_t kHistogramCount = arbitrage::harness::detail::kMaxHistogramInstances + 1u;
    std::array<std::unique_ptr<LatencyHistogram>, kHistogramCount> histograms;
    for (auto& histogram : histograms)
        histogram = std::make_unique<LatencyHistogram>("cache_collision");

    for (std::size_t passIndex = 0u; passIndex < 10u; ++passIndex)
        for (auto& histogram : histograms)
            histogram->recordSample(NanosecondDuration{ 1'000 });

    for (const auto& histogram : histograms)
    {
        EXPECT_EQ(histogram->totalSampleCount(), 10u);
        EXPECT_EQ(histogram->droppedSampleCount(), 0u);
    }
}

TEST(LatencyHistogram, ReconstructedHistogramDoesNotReuseStaleCachedStorage)
{
    std::optional<LatencyHistogram> histogram;
    for (std::size_t instanceIndex = 0u;
         instanceIndex < 2u * arbitrage::harness::detail::kMaxHistogramInstances; ++instanceIndex)
    {
        histogram.emplace("reconstructed");
        histogram->recordSample(NanosecondDuration{ 1'000 });
        EXPECT_EQ(histogram->totalSampleCount(), 1u);
        EXPECT_EQ(histogram->p50().nanoseconds, 992);
        histogram.reset();
    }
}

// ---------------------------------------------------------------------------
// Empty histogram
// ---------------------------------------------------------------------------

TEST(LatencyHistogram, EmptyHistogramReturnsZeroForAllPercentiles)
{
    LatencyHistogram histogram{ "empty_test" };

    EXPECT_EQ(histogram.p50().nanoseconds,   0);
    EXPECT_EQ(histogram.p99().nanoseconds,   0);
    EXPECT_EQ(histogram.p999().nanoseconds,  0);
    EXPECT_EQ(histogram.p9999().nanoseconds, 0);
    EXPECT_EQ(histogram.totalSampleCount(),  0u);
}

// ---------------------------------------------------------------------------
// Name
// ---------------------------------------------------------------------------

TEST(LatencyHistogram, NameIsPreservedCorrectly)
{
    LatencyHistogram histogram{ "parse_to_book_update" };
    EXPECT_EQ(histogram.name(), "parse_to_book_update");
}

// ---------------------------------------------------------------------------
// Sample count
// ---------------------------------------------------------------------------

TEST(LatencyHistogram, TotalSampleCountMatchesNumberOfRecordedSamples)
{
    LatencyHistogram histogram{ "count_test" };

    constexpr uint64_t kSampleCount = 1000;
    for (uint64_t sampleIndex = 0; sampleIndex < kSampleCount; ++sampleIndex)
        histogram.recordSample(NanosecondDuration{ 500 });

    EXPECT_EQ(histogram.totalSampleCount(), kSampleCount);
}

// ---------------------------------------------------------------------------
// Bucket mapping
// ---------------------------------------------------------------------------

TEST(LatencyHistogram, ZeroAndNegativeLatencyMapToBucketZero)
{
    LatencyHistogram histogram{ "bucket_zero_test" };

    histogram.recordSample(NanosecondDuration{ 0 });
    histogram.recordSample(NanosecondDuration{ -100 });

    // Both map to bucket 0 (lower bound = 0)
    EXPECT_EQ(histogram.p50().nanoseconds, 0);
    EXPECT_EQ(histogram.p99().nanoseconds, 0);
}

TEST(LatencyHistogram, OneMicrosecondSampleMapsToCorrectBucket)
{
    LatencyHistogram histogram{ "one_us_test" };

    // 1,000 ns: order = 9, coarseLevel = 5, subBucket = 15, flat = 111,
    // lower bound = (16 + 15) << 5 = 31 * 32 = 992 ns.
    constexpr int64_t kOneMicrosecondNanoseconds = 1'000;
    constexpr int64_t kExpectedBucketLowerBound  =   992;

    histogram.recordSample(NanosecondDuration{ kOneMicrosecondNanoseconds });

    EXPECT_EQ(histogram.p50().nanoseconds, kExpectedBucketLowerBound)
        << "1µs sample should map to bucket with lower bound 992 ns";
}

TEST(LatencyHistogram, OneMillisecondSampleMapsToCorrectBucket)
{
    LatencyHistogram histogram{ "one_ms_test" };

    // 1,000,000 ns: order = 19, coarseLevel = 15, subBucket = 14, flat = 270,
    // lower bound = (16 + 14) << 15 = 30 * 32768 = 983,040 ns.
    constexpr int64_t kOneMillisecondNanoseconds = 1'000'000;
    constexpr int64_t kExpectedBucketLowerBound  =   983'040;

    histogram.recordSample(NanosecondDuration{ kOneMillisecondNanoseconds });

    EXPECT_EQ(histogram.p50().nanoseconds, kExpectedBucketLowerBound)
        << "1ms sample should map to bucket with lower bound 983,040 ns";
}

// ---------------------------------------------------------------------------
// Uniform distribution — all samples in the same bucket
// ---------------------------------------------------------------------------

TEST(LatencyHistogram, OneMillionUniformSamplesProduceConsistentPercentiles)
{
    LatencyHistogram histogram{ "uniform_test" };

    // All samples at exactly 1µs → all land in bucket 111 (lower bound 992 ns)
    constexpr uint64_t kSampleCount             = 1'000'000;
    constexpr int64_t  kSampleNanoseconds       = 1'000;
    constexpr int64_t  kExpectedBucketLowerBound =   992;

    for (uint64_t sampleIndex = 0; sampleIndex < kSampleCount; ++sampleIndex)
        histogram.recordSample(NanosecondDuration{ kSampleNanoseconds });

    EXPECT_EQ(histogram.p50().nanoseconds,   kExpectedBucketLowerBound);
    EXPECT_EQ(histogram.p95().nanoseconds,   kExpectedBucketLowerBound);
    EXPECT_EQ(histogram.p99().nanoseconds,   kExpectedBucketLowerBound);
    EXPECT_EQ(histogram.p999().nanoseconds,  kExpectedBucketLowerBound);
    EXPECT_EQ(histogram.p9999().nanoseconds, kExpectedBucketLowerBound);
    EXPECT_EQ(histogram.totalSampleCount(),  kSampleCount);
}

// ---------------------------------------------------------------------------
// Bimodal distribution — the critical test that confirms tail detection
// ---------------------------------------------------------------------------

TEST(LatencyHistogram, BimodalDistributionTailAppearsAtCorrectPercentile)
{
    LatencyHistogram histogram{ "bimodal_test" };

    // 990,000 samples at 1µs (fast path) + 10,000 samples at 1ms (slow outliers)
    // p99  = 990,000th sample → still in the 1µs bucket (lower bound 992 ns)
    // p999 = 999,000th sample → into the 1ms bucket (lower bound 983,040 ns)

    constexpr uint64_t kFastSampleCount       = 990'000;
    constexpr uint64_t kSlowSampleCount       =  10'000;
    constexpr int64_t  kFastNanoseconds       =   1'000;   // 1 µs
    constexpr int64_t  kSlowNanoseconds       = 1'000'000; // 1 ms
    constexpr int64_t  kFastBucketLowerBound  =     992;   // bucket 111
    constexpr int64_t  kSlowBucketLowerBound  = 983'040;   // bucket 270

    for (uint64_t fastIndex = 0; fastIndex < kFastSampleCount; ++fastIndex)
        histogram.recordSample(NanosecondDuration{ kFastNanoseconds });

    for (uint64_t slowIndex = 0; slowIndex < kSlowSampleCount; ++slowIndex)
        histogram.recordSample(NanosecondDuration{ kSlowNanoseconds });

    // p99 must be in the fast (1µs) bucket — the outliers haven't appeared yet
    EXPECT_EQ(histogram.p99().nanoseconds, kFastBucketLowerBound)
        << "p99 should reflect the fast cluster (1µs lower bound 992 ns), not the slow tail";

    // p999 must be in the slow (1ms) bucket — the tail is captured here
    EXPECT_EQ(histogram.p999().nanoseconds, kSlowBucketLowerBound)
        << "p999 should reveal the slow outliers (1ms lower bound 983040 ns), not the fast cluster";

    // The two are different — confirming the histogram separates the distributions
    EXPECT_LT(histogram.p99().nanoseconds, histogram.p999().nanoseconds)
        << "p99 < p999 in a bimodal distribution — tail must be detectable";
}

// ---------------------------------------------------------------------------
// Monotonicity
// ---------------------------------------------------------------------------

TEST(LatencyHistogram, PercentilesAreMonotonicallyNonDecreasing)
{
    LatencyHistogram histogram{ "monotone_test" };

    // Mix of samples across several decades to stress the ordering
    for (int64_t nanoseconds : { 50LL, 500LL, 5'000LL, 50'000LL, 500'000LL })
        for (int repetition = 0; repetition < 100; ++repetition)
            histogram.recordSample(NanosecondDuration{ nanoseconds });

    EXPECT_LE(histogram.p50().nanoseconds,  histogram.p95().nanoseconds);
    EXPECT_LE(histogram.p95().nanoseconds,  histogram.p99().nanoseconds);
    EXPECT_LE(histogram.p99().nanoseconds,  histogram.p999().nanoseconds);
    EXPECT_LE(histogram.p999().nanoseconds, histogram.p9999().nanoseconds);
}

// ---------------------------------------------------------------------------
// Reset
// ---------------------------------------------------------------------------

TEST(LatencyHistogram, ResetClearsAllCountersAndPercentilesReturnZero)
{
    LatencyHistogram histogram{ "reset_test" };

    for (int sampleIndex = 0; sampleIndex < 1000; ++sampleIndex)
        histogram.recordSample(NanosecondDuration{ 1'000 });

    ASSERT_EQ(histogram.totalSampleCount(), 1000u);

    histogram.reset();

    EXPECT_EQ(histogram.totalSampleCount(),  0u);
    EXPECT_EQ(histogram.p50().nanoseconds,   0);
    EXPECT_EQ(histogram.p99().nanoseconds,   0);
    EXPECT_EQ(histogram.p999().nanoseconds,  0);
    EXPECT_EQ(histogram.p9999().nanoseconds, 0);
}

// ---------------------------------------------------------------------------
// Very large latency — must not overflow bucket array
// ---------------------------------------------------------------------------

TEST(LatencyHistogram, VeryLargeLatencyClampedToLastBucket)
{
    LatencyHistogram histogram{ "overflow_test" };

    // Record a multi-second latency — must not crash or corrupt memory
    histogram.recordSample(NanosecondDuration{ 5'000'000'000LL });  // 5 seconds

    EXPECT_EQ(histogram.totalSampleCount(), 1u);
    // p50 should be some valid lower bound — not zero, not garbage
    EXPECT_GT(histogram.p50().nanoseconds, 0);
}
