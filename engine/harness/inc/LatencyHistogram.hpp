#pragma once

// LatencyHistogram.hpp — HDR-style(High Dynamic Range) percentile tracker with thread-local recording.
//
// Hot thread: recordSample() — plain non-atomic increments into thread-local
//   storage. Zero atomic operations. Zero false sharing between threads.
//   Warm-path cost: ~3–5 ns (one TLS bool check + two plain increments).
//
// Telemetry thread: p50()/p99()/p999() — aggregates all registered
//   thread-local snapshots under a mutex. Never returns garbage even under
//   concurrent recording; slightly stale is the worst case.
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
//   recordSample() — hot-path safe (no atomics, no locks, TLS only).
//   percentile()   — cold-path safe (aggregates all TLS copies under registryMutex_).
//   reset()        — NOT thread-safe; call only when no recording is in progress.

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
// detail — HDR bucket constants and the thread-local storage pool.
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

// Maximum simultaneous LatencyHistogram instances across the whole process.
// Raise this constant if you add more measurement points.
// TLS cost per thread: 64 × 7744 bytes ≈ 484 KB (dynamic TLS, not stack).
inline constexpr std::size_t kMaxHistogramInstances = 64u;

// Maximum threads that may call recordSample() on any single histogram.
inline constexpr std::size_t kMaxRecordingThreads   =  8u;

// Per-thread, per-histogram bucket data.
// alignas(64): each thread's block lands on its own cache line, so no two
// thread-local copies ever share a cache line (zero false sharing).
struct alignas(64) ThreadLocalBucketData
{
    std::array<uint64_t, kBucketCount> bucketCounts{}; //960 values array (fine + coarse buckets)
    uint64_t                           totalSamples{ 0u };
};

// Global thread-local pool — one allocation per thread, zero-initialised on
// first touch. Indexed by LatencyHistogram::histogramId_.
struct ThreadLocalPool
{
    std::array<ThreadLocalBucketData, kMaxHistogramInstances> data{}; // per-histogram, per-thread bucket data //64instances of thread local pool per thread (1 thread local pool has 960 buckets)
    std::array<bool,                  kMaxHistogramInstances> isRegistered{};
};

// 'inline' ensures a single definition across translation units (C++17/20).
// TLS stands for Thread-Local Storage.
// it looks like global variable shared between threds but when we use thread_local, each thread gets its own instance.
inline thread_local ThreadLocalPool tlsPool;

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

    // Per-instance identity for TLS pool indexing ---------------------------

    inline static std::atomic<std::size_t> sNextHistogramId_{ 0u };
    const std::size_t                      histogramId_;

    // Thread registry -------------------------------------------------------
    // Entries are appended under registryMutex_ exactly once per
    // (thread, histogram) pair. After the first recordSample() call,
    // the hot path never touches this mutex again.

    mutable std::mutex registryMutex_{};
    std::array<detail::ThreadLocalBucketData*, detail::kMaxRecordingThreads>
                       registeredThreadData_{};
    std::size_t        registeredThreadCount_{ 0u };

    std::string histogramName_;

    // Lower bound of a flat bucket index (nanoseconds) — cold path helper.
    [[nodiscard]] static int64_t lowerBoundOfBucketNanoseconds(
        std::size_t flatBucketIndex) noexcept;

    // Registers the calling thread's TLS slot on first use.
    // [[unlikely]] cold path — fires exactly once per (thread, histogram) pair.
    void registerCurrentThread() noexcept;

public:
    explicit LatencyHistogram(std::string_view histogramName);

    LatencyHistogram(const LatencyHistogram&)            = delete;
    LatencyHistogram& operator=(const LatencyHistogram&) = delete;

    // -----------------------------------------------------------------------
    // recordSample — hot-thread facing, inline.
    //
    // After the first call from a given thread:
    //   • one bool load from TLS                (branch predicted not-taken, ~free)
    //   • one array index + increment           (register speed)
    //   • one compiler barrier (zero asm emitted on any architecture)
    //   • one totalSamples increment            (register speed)
    // Zero atomic operations. Zero inter-thread cache-line traffic.
    //
    // The compiler barrier (std::atomic_signal_fence) prevents the compiler's
    // instruction scheduler from reordering the two plain writes.  Without it
    // the compiler could legally write totalSamples before bucketCounts[idx],
    // causing the telemetry thread to see a totalSamples count that is one
    // ahead of the bucket sum and fall through to the last-bucket sentinel.
    // atomic_signal_fence emits zero hardware instructions — it only constrains
    // the optimizer — so there is no runtime cost on any architecture.
    // -----------------------------------------------------------------------
    void recordSample(NanosecondDuration latency) noexcept
    {
        if (!detail::tlsPool.isRegistered[histogramId_]) [[unlikely]]
            registerCurrentThread();

        detail::ThreadLocalBucketData& localData =
            detail::tlsPool.data[histogramId_];

        ++localData.bucketCounts[computeBucketIndex(latency.nanoseconds)];

        // Compiler-only barrier: bucket write must be visible to the compiler
        // before totalSamples is written.  No hardware fence instruction emitted.
        std::atomic_signal_fence(std::memory_order_release);

        ++localData.totalSamples;
    }

    // Telemetry — cold path, aggregates all registered thread-local copies.
    // percentileFraction: 0.5 = p50, 0.99 = p99, 0.999 = p99.9, 0.9999 = p99.99
    [[nodiscard]] NanosecondDuration percentile(double percentileFraction) const noexcept;

    [[nodiscard]] NanosecondDuration p50()   const noexcept { return percentile(0.50);   }
    [[nodiscard]] NanosecondDuration p95()   const noexcept { return percentile(0.95);   }
    [[nodiscard]] NanosecondDuration p99()   const noexcept { return percentile(0.99);   }
    [[nodiscard]] NanosecondDuration p999()  const noexcept { return percentile(0.999);  }
    [[nodiscard]] NanosecondDuration p9999() const noexcept { return percentile(0.9999); }

    [[nodiscard]] uint64_t         totalSampleCount() const noexcept;
    [[nodiscard]] std::string_view name()             const noexcept;

    // Not thread-safe — call only when no recording is in progress.
    void reset() noexcept;
};

}  // namespace arbitrage::harness
