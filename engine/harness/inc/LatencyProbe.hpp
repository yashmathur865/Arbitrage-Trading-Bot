#pragma once

// LatencyProbe.hpp — RAII auto-timer for hot-path boundary measurement.
//
// Construction: one rdtsc read, stored on the stack.
// Destruction:  one rdtsc read, convertToNanoseconds(), recordSample().
//
// The entire probe costs two rdtsc instructions (≈7 ns each) plus the
// histogram's TLS write.  No heap, no syscalls, no locks.
//
// Intended usage at every hot-path boundary:
//
//   {
//       LatencyProbe bookUpdateProbe{ bookUpdateHistogram };
//       applyDepthDelta(delta);
//   }  // ← recordSample() fires here automatically

#include "harness/inc/CpuClock.hpp"
#include "harness/inc/LatencyHistogram.hpp"

namespace arbitrage::harness {

class LatencyProbe
{
    LatencyHistogram&  targetHistogram_;
    const CpuTimestamp startTimestamp_;

public:
    explicit LatencyProbe(LatencyHistogram& targetHistogram) noexcept
        : targetHistogram_{ targetHistogram }
        , startTimestamp_{ readCurrentTimestamp() }
    {}

    ~LatencyProbe() noexcept
    {
        const CpuTimestamp endTimestamp = readCurrentTimestamp();
        targetHistogram_.recordSample(
            convertToNanoseconds(startTimestamp_, endTimestamp));
    }

    LatencyProbe(const LatencyProbe&)            = delete;
    LatencyProbe& operator=(const LatencyProbe&) = delete;
    LatencyProbe(LatencyProbe&&)                 = delete;
    LatencyProbe& operator=(LatencyProbe&&)      = delete;
};

}  // namespace arbitrage::harness

