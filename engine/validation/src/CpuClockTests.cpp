#include <gtest/gtest.h>
#include "harness/inc/CpuClock.hpp"

#include <thread>
#include <chrono>

// CpuClockTests.cpp — validates TSC calibration, timestamp monotonicity,
// nanosecond conversion accuracy, and wall-clock correctness.

using namespace arbitrage::harness;

// ---------------------------------------------------------------------------
// Test fixture: calibrates the clock once for the entire test suite.
// GTest runs SetUpTestSuite() before the first test in this fixture class.
// ---------------------------------------------------------------------------

class CpuClockTest : public ::testing::Test
{
protected:
    static void SetUpTestSuite()
    {
        calibrateCpuClock();
    }
};

// ---------------------------------------------------------------------------
// Calibration
// ---------------------------------------------------------------------------

TEST_F(CpuClockTest, CalibratedFrequencyIsInReasonableRangeForModernHardware)
{
    const double frequencyGigahertz = readCalibratedTscFrequencyGigahertz();

#ifdef ARBITRAGE_PLATFORM_LINUX
    // Modern CPUs run between 1 GHz (power-save) and 6 GHz (overclocked).
    // TSC frequency is typically the base frequency, not boost.
    constexpr double kMinimumReasonableFrequencyGigahertz = 0.5;
    constexpr double kMaximumReasonableFrequencyGigahertz = 6.5;

    EXPECT_GT(frequencyGigahertz, kMinimumReasonableFrequencyGigahertz)
        << "TSC frequency too low: " << frequencyGigahertz << " GHz — calibration likely failed";
    EXPECT_LT(frequencyGigahertz, kMaximumReasonableFrequencyGigahertz)
        << "TSC frequency too high: " << frequencyGigahertz << " GHz — calibration likely failed";

    // Report the measured frequency so it appears in verbose test output.
    std::printf("       Measured TSC frequency: %.3f GHz\n", frequencyGigahertz);
#else
    // On non-Linux, frequency is reported as 0.0 (chrono path, no TSC).
    EXPECT_DOUBLE_EQ(frequencyGigahertz, 0.0);
#endif
}

// ---------------------------------------------------------------------------
// Timestamp monotonicity
// ---------------------------------------------------------------------------

TEST_F(CpuClockTest, SuccessiveTimestampsAreMonotonicallyIncreasing)
{
    const CpuTimestamp firstTimestamp  = readCurrentTimestamp();
    const CpuTimestamp secondTimestamp = readCurrentTimestamp();

    EXPECT_GE(secondTimestamp.ticks, firstTimestamp.ticks)
        << "Second timestamp must be >= first (monotonic TSC requirement)";
}

TEST_F(CpuClockTest, TimestampAfterSleepIsAlwaysAfterTimestampBefore)
{
    const CpuTimestamp before = readCurrentTimestamp();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const CpuTimestamp after  = readCurrentTimestamp();

    EXPECT_TRUE(after.isAfter(before))
        << "Timestamp after 1ms sleep must be greater than timestamp before";
}

TEST_F(CpuClockTest, OneMillionConsecutiveTimestampsAreAllMonotonic)
{
    constexpr int kReadCount = 1'000'000;

    CpuTimestamp previousTimestamp = readCurrentTimestamp();
    int          violationCount    = 0;

    for (int readIndex = 0; readIndex < kReadCount; ++readIndex)
    {
        const CpuTimestamp currentTimestamp = readCurrentTimestamp();
        if (currentTimestamp.ticks < previousTimestamp.ticks)
            ++violationCount;
        previousTimestamp = currentTimestamp;
    }

    EXPECT_EQ(violationCount, 0)
        << violationCount << " monotonicity violations in " << kReadCount << " reads";
}

// ---------------------------------------------------------------------------
// Conversion accuracy
// ---------------------------------------------------------------------------

TEST_F(CpuClockTest, TenMillisecondSleepConvertsToCorrectNanosecondRange)
{
    // Sleep for 10ms and verify the TSC-derived duration is in the right ballpark.
    // We allow a wide tolerance (5ms – 100ms) because:
    //   - WSL2 scheduler may delay the sleep beyond 10ms.
    //   - The goal is to confirm conversion is in the right order of magnitude,
    //     not to validate scheduler precision.
    constexpr int64_t kSleepRequestMilliseconds  = 10;
    constexpr int64_t kMinimumExpectedNanoseconds = 5'000'000;    // 5 ms
    constexpr int64_t kMaximumExpectedNanoseconds = 100'000'000;  // 100 ms

    const CpuTimestamp      before   = readCurrentTimestamp();
    std::this_thread::sleep_for(std::chrono::milliseconds(kSleepRequestMilliseconds));
    const CpuTimestamp      after    = readCurrentTimestamp();
    const NanosecondDuration measured = convertToNanoseconds(before, after);

    EXPECT_GT(measured.nanoseconds, kMinimumExpectedNanoseconds)
        << "Measured " << measured.nanoseconds << " ns — expected at least "
        << kMinimumExpectedNanoseconds << " ns for a " << kSleepRequestMilliseconds << " ms sleep";

    EXPECT_LT(measured.nanoseconds, kMaximumExpectedNanoseconds)
        << "Measured " << measured.nanoseconds << " ns — expected at most "
        << kMaximumExpectedNanoseconds << " ns (scheduler is unusually slow)";

    std::printf("       10ms sleep measured as: %.3f ms\n",
                static_cast<double>(measured.nanoseconds) / 1'000'000.0);
}

TEST_F(CpuClockTest, ZeroDeltaTimestampConvertsToZeroOrNearZeroNanoseconds)
{
    // Two timestamps taken back-to-back should produce a duration very close to zero.
    // We allow up to 1000ns (1µs) — more than enough for two consecutive rdtsc reads.
    constexpr int64_t kMaximumExpectedOverheadNanoseconds = 1000;

    const CpuTimestamp      same     = readCurrentTimestamp();
    const NanosecondDuration duration = convertToNanoseconds(same, same);

    EXPECT_GE(duration.nanoseconds, 0)
        << "Duration from identical timestamps must be non-negative";
    EXPECT_LT(duration.nanoseconds, kMaximumExpectedOverheadNanoseconds)
        << "Duration from identical timestamps is unreasonably large: "
        << duration.nanoseconds << " ns";
}

// ---------------------------------------------------------------------------
// NanosecondDuration helpers
// ---------------------------------------------------------------------------

TEST_F(CpuClockTest, NanosecondDurationIsLessThanComparesCorrectly)
{
    const NanosecondDuration smallDuration{ 100 };
    const NanosecondDuration largeDuration{ 1000 };

    EXPECT_TRUE(smallDuration.isLessThan(largeDuration));
    EXPECT_FALSE(largeDuration.isLessThan(smallDuration));
}

TEST_F(CpuClockTest, NanosecondDurationIsGreaterThanComparesCorrectly)
{
    const NanosecondDuration smallDuration{ 100 };
    const NanosecondDuration largeDuration{ 1000 };

    EXPECT_TRUE(largeDuration.isGreaterThan(smallDuration));
    EXPECT_FALSE(smallDuration.isGreaterThan(largeDuration));
}

TEST_F(CpuClockTest, NanosecondDurationAdditionIsCorrect)
{
    const NanosecondDuration firstDuration { 300 };
    const NanosecondDuration secondDuration{ 700 };
    const NanosecondDuration sum = firstDuration + secondDuration;

    EXPECT_EQ(sum.nanoseconds, 1000);
}

// ---------------------------------------------------------------------------
// Wall clock
// ---------------------------------------------------------------------------

TEST_F(CpuClockTest, WallClockNanosecondsIsAfterYear2020)
{
    // Unix epoch nanoseconds for 2020-01-01 00:00:00 UTC
    constexpr int64_t kYear2020EpochNanoseconds = 1'577'836'800LL * 1'000'000'000LL;

    const int64_t wallClockNanoseconds = readWallClockNanoseconds();

    EXPECT_GT(wallClockNanoseconds, kYear2020EpochNanoseconds)
        << "Wall clock returned a timestamp before 2020 — system clock may be wrong";
}

TEST_F(CpuClockTest, SuccessiveWallClockReadsAreMonotonicallyIncreasing)
{
    const int64_t firstRead  = readWallClockNanoseconds();
    const int64_t secondRead = readWallClockNanoseconds();

    EXPECT_GE(secondRead, firstRead)
        << "Wall clock must not go backwards between successive reads";
}
