#include <gtest/gtest.h>

#include "harness/inc/CpuClock.hpp"
#include "harness/inc/LatencyHistogram.hpp"
#include "harness/inc/LatencyProbe.hpp"

#include <chrono>
#include <thread>

// LatencyProbeTests.cpp — validates RAII scope-timer behaviour.
//
// The probe must:
//   1. Record exactly one sample per scope.
//   2. Record a strictly positive duration even for a no-op body.
//   3. Capture a real sleep interval within a generous tolerance.
//   4. Accumulate multiple scopes into the same histogram.

using arbitrage::harness::LatencyHistogram;
using arbitrage::harness::LatencyProbe;

// ---------------------------------------------------------------------------
// Fixture: calibrate the TSC once for the entire test suite.
// calibrateCpuClock() sleeps 100 ms — running it once avoids 4 × 100 ms.
// ---------------------------------------------------------------------------

class LatencyProbeTest : public ::testing::Test
{
protected:
    static void SetUpTestSuite()
    {
        arbitrage::harness::calibrateCpuClock();
    }
};

// ---------------------------------------------------------------------------

TEST_F(LatencyProbeTest, ProbeRecordsExactlyOneSamplePerScope)
{
    LatencyHistogram histogram{ "probe_count_test" };

    {
        LatencyProbe probe{ histogram };
        // No-op body — probe records on destruction.
    }

    EXPECT_EQ(histogram.totalSampleCount(), 1u);
}

TEST_F(LatencyProbeTest, ProbeRecordsPositiveDurationForNoOpBody)
{
    LatencyHistogram histogram{ "probe_positive_test" };

    {
        LatencyProbe probe{ histogram };
        // Two rdtsc reads must differ by at least one tick.
    }

    EXPECT_GT(histogram.p50().nanoseconds, 0)
        << "even a no-op probe must record a positive elapsed time";
}

TEST_F(LatencyProbeTest, ProbeCaptures1MicrosecondSleepWithinTolerance)
{
    LatencyHistogram histogram{ "probe_sleep_test" };

    {
        LatencyProbe probe{ histogram };
        std::this_thread::sleep_for(std::chrono::microseconds(1));
    }

    // sleep_for(1 µs) is not perfectly precise on Linux, but is guaranteed
    // to sleep for at least the requested duration.  Accept >= 800 ns to
    // avoid flakiness on a loaded CI machine.
    constexpr int64_t kMinimumExpectedNanoseconds = 800;
    EXPECT_GE(histogram.p50().nanoseconds, kMinimumExpectedNanoseconds)
        << "1 µs sleep should produce a recorded latency of at least 800 ns";
}

TEST_F(LatencyProbeTest, MultipleProbeScopesAccumulateInSameHistogram)
{
    LatencyHistogram histogram{ "probe_accumulate_test" };

    constexpr std::size_t kProbeCount = 100u;
    for (std::size_t probeIndex = 0u; probeIndex < kProbeCount; ++probeIndex)
    {
        LatencyProbe probe{ histogram };
    }

    EXPECT_EQ(histogram.totalSampleCount(), kProbeCount)
        << "each probe scope must add exactly one sample to the histogram";
}
