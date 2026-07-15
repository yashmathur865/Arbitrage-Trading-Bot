#pragma once

// CpuClock.hpp — the single source of time for all hot-path measurements.
//
// On Linux/WSL2: readCurrentTimestamp() wraps __rdtsc() (one hardware instruction,
// no syscall). convertToNanoseconds() multiplies by the calibrated ratio.
//
// On other platforms: falls back to std::chrono::steady_clock. CpuTimestamp.ticks
// are nanoseconds directly, so convertToNanoseconds() is a subtraction.
//
// Hot-path functions are inline here. Cold-path functions (calibration, wall clock,
// frequency reporting) are implemented in harness/src/CpuClock.cpp.

#include <cstdint>
#include <cassert>

#ifdef ARBITRAGE_PLATFORM_LINUX
    #include <x86intrin.h>   // __rdtsc()
#else
    #include <chrono>
#endif

namespace arbitrage::harness {

// ---------------------------------------------------------------------------
// Strong type wrappers — a CpuTimestamp cannot be accidentally used as a
// duration, and a NanosecondDuration cannot be passed where a timestamp is expected.
// ---------------------------------------------------------------------------

struct CpuTimestamp
{
    uint64_t ticks;

    [[nodiscard]] bool isAfter(CpuTimestamp other) const noexcept
    {
        return ticks > other.ticks;
    }
};

struct NanosecondDuration
{
    int64_t nanoseconds;

    [[nodiscard]] NanosecondDuration operator+(NanosecondDuration other) const noexcept
    {
        return NanosecondDuration{ nanoseconds + other.nanoseconds };
    }

    [[nodiscard]] bool isLessThan(NanosecondDuration other) const noexcept
    {
        return nanoseconds < other.nanoseconds;
    }

    [[nodiscard]] bool isGreaterThan(NanosecondDuration other) const noexcept
    {
        return nanoseconds > other.nanoseconds;
    }
};

// ---------------------------------------------------------------------------
// Internal calibration state — read by the inline hot-path functions below.
// Set once by calibrateCpuClock(); read-only everywhere after that.
// ---------------------------------------------------------------------------

namespace detail {

#ifdef ARBITRAGE_PLATFORM_LINUX
    inline double nanosecondsPerTick   = 0.0;
    inline bool   isCpuClockCalibrated = false;
#endif

}  // namespace detail

// ---------------------------------------------------------------------------
// Cold-path declarations — implemented in harness/src/CpuClock.cpp.
// ---------------------------------------------------------------------------

// Measures the TSC tick rate against CLOCK_MONOTONIC (100ms sleep).
// Must be called once at engine startup before any convertToNanoseconds() call.
// No-op on non-Linux platforms.
void calibrateCpuClock();

// Returns nanoseconds since the Unix epoch. For log timestamps, not interval measurement.
[[nodiscard]] int64_t readWallClockNanoseconds() noexcept;

// Returns the measured TSC frequency in GHz. For validation and reporting only.
[[nodiscard]] double readCalibratedTscFrequencyGigahertz() noexcept;

// ---------------------------------------------------------------------------
// readCurrentTimestamp — hot-path inline.
//
// Reads the CPU Time Stamp Counter in a single RDTSC instruction, no syscall.
// RDTSC is not fully serializing — correct trade-off for latency measurement.
// ---------------------------------------------------------------------------
[[nodiscard]] inline CpuTimestamp readCurrentTimestamp() noexcept
{
#ifdef ARBITRAGE_PLATFORM_LINUX
    return CpuTimestamp{ __rdtsc() };
#else
    const auto elapsedTime = std::chrono::steady_clock::now().time_since_epoch();
    return CpuTimestamp{ static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(elapsedTime).count())
    };
#endif
}

// ---------------------------------------------------------------------------
// convertToNanoseconds — hot-path inline.
//
// Converts a pair of CpuTimestamps to a NanosecondDuration using the
// calibrated ratio. On Linux: one multiply. On non-Linux: one subtraction.
// Requires: calibrateCpuClock() was called beforehand on Linux.
// ---------------------------------------------------------------------------
[[nodiscard]] inline NanosecondDuration convertToNanoseconds(CpuTimestamp start,
                                                              CpuTimestamp end) noexcept
{
#ifdef ARBITRAGE_PLATFORM_LINUX
    assert(detail::isCpuClockCalibrated &&
        "convertToNanoseconds called before calibrateCpuClock()");

    const uint64_t tickDelta = end.ticks - start.ticks;
    return NanosecondDuration{
        static_cast<int64_t>(
            static_cast<double>(tickDelta) * detail::nanosecondsPerTick
        )
    };
#else
    return NanosecondDuration{
        static_cast<int64_t>(end.ticks) - static_cast<int64_t>(start.ticks)
    };
#endif
}

}  // namespace arbitrage::harness
