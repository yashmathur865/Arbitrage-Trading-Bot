#pragma once

// LatencyHistogram.hpp — HDR-style(High Dynamic Range) percentile tracker with thread-local recording.
//
// Writers use separate histogram-owned slots with relaxed atomic counters.
// Readers obtain approximate snapshots; samples survive writer-thread exit.
//
// Resolution: HDR sub-bucket design with kSubBucketBitCount = 4 (16 sub-buckets
//   per power-of-two band), removing the coarse bucket-boundary cliff:
//
//   Old (pure power-of-two)        New (16 sub-buckets per band)
//   p99 at 950 ns → reports 512 ns   p99 at 950 ns → reports 928 ns
//   p99 at 1 µs   → reports 512 ns   p99 at 1 µs   → reports 992 ns
//   p99 at 1 ms   → reports 524 µs   p99 at 1 ms   → reports 983 µs
//
// Thread-safety model:
//   recordSample() — locks only on a TLS cache miss; one writer per slot.
//   percentile()   — safe during recording, but not an instantaneous snapshot.
//   reset() and destruction require all recording and reading calls to stop.

#include "harness/inc/CpuClock.hpp"

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

namespace arbitrage::harness {

// ---------------------------------------------------------------------------
// detail — HDR buckets, owned writer storage, and per-thread registration cache.
// ---------------------------------------------------------------------------
namespace detail {

inline constexpr std::size_t kSubBucketBitCount = 4u;
inline constexpr std::size_t kSubBucketCount    = 1u << kSubBucketBitCount;   // 16

// NanosecondDuration holds int64_t; max positive value = 2^63 − 1.
// std::bit_width(2^63 − 1) = 63  →  max order = 62.
// Fine range  : kSubBucketCount buckets  (values 0 to kSubBucketCount − 1, 1 ns resolution).
// Coarse range: (63 − kSubBucketBitCount) coarse levels × kSubBucketCount sub-buckets.
inline constexpr std::size_t kBucketCount =
    kSubBucketCount + (63u - kSubBucketBitCount) * kSubBucketCount;           // 960 (16 + 59*16) // total number of buckets including fine and coarse ranges (4 bands till 2^4 has 16...remaining 59bands are)

// Number of cached histogram registrations per thread, not an instance limit.
inline constexpr std::size_t kMaxHistogramInstances = 64u;

// Maximum distinct writer threads over one histogram's lifetime; slots are not recycled.
inline constexpr std::size_t kMaxRecordingThreads   =  8u;

static_assert(std::atomic<uint64_t>::is_always_lock_free);

// Separate cache lines prevent false sharing between writer slots.
struct alignas(64) HistogramWriterSlot
{
    std::array<std::atomic<uint64_t>, kBucketCount> bucketCounts{};
    uint64_t writerId{ 0u };
};

// Cached pointers are dereferenced only after checking the histogram identity.
struct HistogramRegistration
{
    uint64_t histogramId{ 0u };
    HistogramWriterSlot* slot{ nullptr };
};

inline thread_local std::array<HistogramRegistration, kMaxHistogramInstances> histogramCache{};
inline std::atomic<uint64_t> nextWriterId{ 1u };
inline thread_local const uint64_t writerId = nextWriterId.fetch_add(1u, std::memory_order_relaxed);

}  // namespace detail

// ---------------------------------------------------------------------------
class LatencyHistogram
{
    // Inline helpers (called on every recordSample) -------------------------

    // Maps a nanosecond duration to a flat bucket index using bitwise ops only.
    // Fine range (0–15 ns): 1 ns resolution, direct mapping.
    // Coarse range: each power-of-two band is divided into kSubBucketCount
    // linear sub-buckets, giving ~1/16th of the band as resolution.
    [[nodiscard]] static constexpr std::size_t computeBucketIndex(
        int64_t nanoseconds) noexcept
    {
        if (nanoseconds <= 0)
            return 0u;

        const uint64_t    value = static_cast<uint64_t>(nanoseconds);
        const std::size_t order = std::bit_width(value) - 1u;   // floor(log2(value))

        if (order < detail::kSubBucketBitCount)
        {
            // Fine range: 1 ns resolution — map directly.
            return static_cast<std::size_t>(value);
        }


        const std::size_t bitShiftAmount   = order - detail::kSubBucketBitCount;
        const std::size_t subBucketIndex   =
            static_cast<std::size_t>(value >> bitShiftAmount) & (detail::kSubBucketCount - 1u);
        const std::size_t coarseLevelIndex = order - detail::kSubBucketBitCount;

        return detail::kSubBucketCount
             + coarseLevelIndex * detail::kSubBucketCount
             + subBucketIndex;
    }

    // Per-instance identity for TLS cache validation ------------------------

    inline static std::atomic<uint64_t> sNextHistogramId_{ 1u };
    const uint64_t histogramId_;

    // Thread registry -------------------------------------------------------
    // Slots remain allocated until histogram destruction, including after thread exit.

    mutable std::mutex registryMutex_{};
    std::array<detail::HistogramWriterSlot, detail::kMaxRecordingThreads> writerSlots_{};
    std::size_t        registeredThreadCount_{ 0u };
    std::atomic<uint64_t> droppedSamples_{ 0u };

    std::string histogramName_;

    // Lower bound of a flat bucket index (nanoseconds) — cold path helper.
    [[nodiscard]] static int64_t lowerBoundOfBucketNanoseconds(
        std::size_t flatBucketIndex) noexcept;

    // Finds or claims a slot on a TLS cache miss; nullptr means writer capacity exhausted.
    [[nodiscard]] detail::HistogramWriterSlot* registerCurrentThread() noexcept;

public:
    explicit LatencyHistogram(std::string_view histogramName);

    LatencyHistogram(const LatencyHistogram&)            = delete;
    LatencyHistogram& operator=(const LatencyHistogram&) = delete;

    // -----------------------------------------------------------------------
    // recordSample — hot-thread facing, inline.
    //
    // Each slot has exactly one writer; relaxed load/store avoids a locked RMW.
    // A generation key prevents reuse of cached pointers after histogram destruction.
    // -----------------------------------------------------------------------
    void recordSample(NanosecondDuration latency) noexcept
    {
        auto& registration = detail::histogramCache[histogramId_ % detail::kMaxHistogramInstances];
        if (registration.histogramId != histogramId_) [[unlikely]]
        {
            registration.slot = registerCurrentThread();
            registration.histogramId = histogramId_;
        }
        if (registration.slot == nullptr) [[unlikely]]
        {
            droppedSamples_.fetch_add(1u, std::memory_order_relaxed);
            return;
        }
        auto& bucket = registration.slot->bucketCounts[computeBucketIndex(latency.nanoseconds)];
        bucket.store(bucket.load(std::memory_order_relaxed) + 1u, std::memory_order_relaxed);
    }

    // Telemetry — cold path, aggregates histogram-owned atomic buckets.
    // percentileFraction: 0.5 = p50, 0.99 = p99, 0.999 = p99.9, 0.9999 = p99.99
    [[nodiscard]] NanosecondDuration percentile(double percentileFraction) const noexcept;

    [[nodiscard]] NanosecondDuration p50()   const noexcept { return percentile(0.50);   }
    [[nodiscard]] NanosecondDuration p95()   const noexcept { return percentile(0.95);   }
    [[nodiscard]] NanosecondDuration p99()   const noexcept { return percentile(0.99);   }
    [[nodiscard]] NanosecondDuration p999()  const noexcept { return percentile(0.999);  }
    [[nodiscard]] NanosecondDuration p9999() const noexcept { return percentile(0.9999); }

    [[nodiscard]] uint64_t         totalSampleCount() const noexcept;
    [[nodiscard]] uint64_t droppedSampleCount() const noexcept
    {
        return droppedSamples_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::string_view name()             const noexcept;

    // Not thread-safe — call only when no recording is in progress.
    void reset() noexcept;
};

}  // namespace arbitrage::harness
