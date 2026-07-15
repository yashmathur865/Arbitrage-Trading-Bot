#pragma once

// LatencyHistogram.hpp — power-of-two bucket histogram for latency percentiles.
//
// Hot thread: recordSample() — two relaxed atomic increments, ~15–25 ns.
// Telemetry thread: p50()/p99()/p999() — declared here, implemented in
//   harness/src/LatencyHistogram.cpp (iterates 64 buckets, cold path).
//
// Resolution: each bucket covers one power-of-two nanosecond band.
//   Bucket 0: 0 ns
//   Bucket k: [2^(k-1), 2^k) ns  for k >= 1
// So p99 at 1 µs resolves to ~512 ns (the lower bound of the [512, 1024) ns bucket).

#include "harness/inc/CpuClock.hpp"

#include <array>
#include <atomic>
#include <bit>           // std::bit_width (C++20, cross-platform)
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace arbitrage::harness {

class LatencyHistogram
{
    static constexpr std::size_t kBucketCount = 64;

    // Hot-path: stays inline — called by the inline recordSample() below.
    // Maps a nanosecond latency to its bucket index in one instruction.
    [[nodiscard]] static std::size_t computeBucketIndex(int64_t nanoseconds) noexcept
    {
        if (nanoseconds <= 0)
            return 0;

        const std::size_t bucketIndex =
            std::bit_width(static_cast<uint64_t>(nanoseconds));

        return (bucketIndex < kBucketCount) ? bucketIndex : (kBucketCount - 1u);
    }

    std::string                                      histogramName_;
    std::array<std::atomic<uint64_t>, kBucketCount> buckets_{};
    std::atomic<uint64_t>                            totalSampleCount_{ 0 };

public:
    explicit LatencyHistogram(std::string_view histogramName);

    LatencyHistogram(const LatencyHistogram&)            = delete;
    LatencyHistogram& operator=(const LatencyHistogram&) = delete;

    // -----------------------------------------------------------------------
    // recordSample — hot-thread facing, inline.
    //
    // One LOCK XADD on the bucket + one LOCK XADD on the total.
    // memory_order_relaxed: counts only need to be eventually visible to the
    // telemetry thread — no happens-before ordering required.
    // -----------------------------------------------------------------------
    void recordSample(NanosecondDuration latency) noexcept
    {
        const std::size_t bucketIndex = computeBucketIndex(latency.nanoseconds);
        buckets_[bucketIndex].fetch_add(1u, std::memory_order_relaxed);
        totalSampleCount_.fetch_add(1u, std::memory_order_relaxed);
    }

    // percentile — telemetry-thread facing, implemented in LatencyHistogram.cpp.
    // percentileFraction: 0.5 = p50, 0.99 = p99, 0.999 = p99.9, 0.9999 = p99.99
    [[nodiscard]] NanosecondDuration percentile(double percentileFraction) const noexcept;

    // Convenience wrappers — inline one-liners that delegate to percentile().
    [[nodiscard]] NanosecondDuration p50()   const noexcept { return percentile(0.50);   }
    [[nodiscard]] NanosecondDuration p95()   const noexcept { return percentile(0.95);   }
    [[nodiscard]] NanosecondDuration p99()   const noexcept { return percentile(0.99);   }
    [[nodiscard]] NanosecondDuration p999()  const noexcept { return percentile(0.999);  }
    [[nodiscard]] NanosecondDuration p9999() const noexcept { return percentile(0.9999); }

    [[nodiscard]] uint64_t        totalSampleCount() const noexcept;
    [[nodiscard]] std::string_view name()            const noexcept;

    // Not thread-safe — call only when no recording is in progress.
    void reset() noexcept;
};

}  // namespace arbitrage::harness
