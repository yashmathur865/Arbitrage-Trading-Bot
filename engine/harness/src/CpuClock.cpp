#include "harness/inc/CpuClock.hpp"

#ifdef ARBITRAGE_PLATFORM_LINUX
    #include <time.h>
    #include <unistd.h>
#else
    #include <chrono>
#endif

namespace arbitrage::harness {

void calibrateCpuClock()
{
#ifdef ARBITRAGE_PLATFORM_LINUX
    constexpr long kCalibrationSleepNanoseconds = 100'000'000;   // 100 ms

    struct timespec clockReadingBefore{};
    struct timespec clockReadingAfter{};

    clock_gettime(CLOCK_MONOTONIC, &clockReadingBefore);
    const uint64_t tscReadingBefore = __rdtsc();

    struct timespec sleepDuration{ .tv_sec = 0, .tv_nsec = kCalibrationSleepNanoseconds };
    nanosleep(&sleepDuration, nullptr);

    const uint64_t tscReadingAfter = __rdtsc();
    clock_gettime(CLOCK_MONOTONIC, &clockReadingAfter);

    const int64_t elapsedWallClockNanoseconds =
        (clockReadingAfter.tv_sec  - clockReadingBefore.tv_sec)  * 1'000'000'000LL +
        (clockReadingAfter.tv_nsec - clockReadingBefore.tv_nsec);

    const uint64_t elapsedTscTicks = tscReadingAfter - tscReadingBefore;

    detail::nanosecondsPerTick =
        static_cast<double>(elapsedWallClockNanoseconds) /
        static_cast<double>(elapsedTscTicks);

    detail::isCpuClockCalibrated = true;
#endif
}

int64_t readWallClockNanoseconds() noexcept
{
#ifdef ARBITRAGE_PLATFORM_LINUX
    struct timespec wallClock{};
    clock_gettime(CLOCK_REALTIME, &wallClock);
    return wallClock.tv_sec * 1'000'000'000LL + wallClock.tv_nsec;
#else
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
#endif
}

double readCalibratedTscFrequencyGigahertz() noexcept
{
#ifdef ARBITRAGE_PLATFORM_LINUX
    if (!detail::isCpuClockCalibrated || detail::nanosecondsPerTick <= 0.0)
        return 0.0;
    // nanosecondsPerTick = ns/tick → ticksPerNanosecond = 1/nanosecondsPerTick
    // 1 GHz = 1 tick/ns, so frequencyGHz = ticksPerNanosecond
    return 1.0 / detail::nanosecondsPerTick;
#else
    return 0.0;
#endif
}

}  // namespace arbitrage::harness
