#pragma once

// ThreadControl.hpp — platform thread management
//
// Every OS-level thread primitive (CPU pinning, scheduler priority, thread naming)
// lives here and nowhere else. Call sites read like English; the ugly system calls
// stay buried in the implementation sections below.
//
// On non-Linux platforms every function compiles and runs as a documented no-op.
// Nothing outside this file ever touches pthread_setaffinity_np or sched_setscheduler.

#include <string_view>
#include <string>
#include <charconv>

#ifdef ARBITRAGE_PLATFORM_LINUX
    #include <pthread.h>
    #include <sched.h>
    #include <unistd.h>
    #include <fstream>
#else
    #include <thread>
#endif

namespace arbitrage::platform {

// ---------------------------------------------------------------------------
// Result type — returned by every function so the caller can decide whether
// to abort or log and continue. Never throws on the hot path.
// ---------------------------------------------------------------------------
struct ThreadControlResult
{
    bool        succeeded;
    std::string failureReason;   // empty when succeeded == true

    [[nodiscard]] static ThreadControlResult success()
    {
        return ThreadControlResult{ true, {} };
    }

    [[nodiscard]] static ThreadControlResult failure(std::string reason)
    {
        return ThreadControlResult{ false, std::move(reason) };
    }
};

// ---------------------------------------------------------------------------
// pinCurrentThreadToCore
//
// Binds the calling thread to exactly one CPU core. On Linux this calls
// pthread_setaffinity_np with a single-bit cpu_set_t. On other platforms
// this is a no-op that returns success so the rest of the engine is unaffected.
//
// Usage:
//   auto result = pinCurrentThreadToCore(2);
//   if (!result.succeeded) logger.logWarning(result.failureReason);
// ---------------------------------------------------------------------------
[[nodiscard]] inline ThreadControlResult pinCurrentThreadToCore(int coreIndex)
{
#ifdef ARBITRAGE_PLATFORM_LINUX
    if (coreIndex < 0)
        return ThreadControlResult::failure("Core index must be non-negative");

    const int availableCoreCount = static_cast<int>(sysconf(_SC_NPROCESSORS_ONLN));
    if (coreIndex >= availableCoreCount)
        return ThreadControlResult::failure(
            "Core index " + std::to_string(coreIndex) +
            " exceeds available core count " + std::to_string(availableCoreCount));

    cpu_set_t coreAffinityMask;
    CPU_ZERO(&coreAffinityMask);
    CPU_SET(coreIndex, &coreAffinityMask);

    const int returnCode = pthread_setaffinity_np(
        pthread_self(),
        sizeof(cpu_set_t),
        &coreAffinityMask
    );

    if (returnCode != 0)
        return ThreadControlResult::failure(
            "pthread_setaffinity_np failed with code " + std::to_string(returnCode));

    return ThreadControlResult::success();
#else
    (void)coreIndex;
    return ThreadControlResult::success();  // no-op on non-Linux
#endif
}

// ---------------------------------------------------------------------------
// setCurrentThreadToRealtimePriority
//
// Elevates the calling thread to SCHED_FIFO with the given priority level
// (1 = lowest real-time, 99 = highest). Requires CAP_SYS_NICE or running
// as root. On non-Linux platforms this is a no-op.
//
// Usage:
//   auto result = setCurrentThreadToRealtimePriority(90);
// ---------------------------------------------------------------------------
[[nodiscard]] inline ThreadControlResult setCurrentThreadToRealtimePriority(int priorityLevel)
{
#ifdef ARBITRAGE_PLATFORM_LINUX
    constexpr int kMinimumRealtimePriority = 1;
    constexpr int kMaximumRealtimePriority = 99;

    if (priorityLevel < kMinimumRealtimePriority || priorityLevel > kMaximumRealtimePriority)
        return ThreadControlResult::failure(
            "Priority level must be between " +
            std::to_string(kMinimumRealtimePriority) + " and " +
            std::to_string(kMaximumRealtimePriority));

    sched_param schedulingParameters{};
    schedulingParameters.sched_priority = priorityLevel;

    const int returnCode = pthread_setschedparam(
        pthread_self(),
        SCHED_FIFO,
        &schedulingParameters
    );

    if (returnCode != 0)
        return ThreadControlResult::failure(
            "pthread_setschedparam failed with code " + std::to_string(returnCode) +
            " (may need CAP_SYS_NICE or root)");

    return ThreadControlResult::success();
#else
    (void)priorityLevel;
    return ThreadControlResult::success();  // no-op on non-Linux
#endif
}

// ---------------------------------------------------------------------------
// setCurrentThreadName
//
// Assigns a human-readable name to the calling thread, visible in tools like
// htop, perf, and /proc. Linux limits thread names to 15 characters + null;
// longer names are silently truncated by the OS.
//
// Usage:
//   setCurrentThreadName("hot_thread");
// ---------------------------------------------------------------------------
[[nodiscard]] inline ThreadControlResult setCurrentThreadName(std::string_view name)
{
#ifdef ARBITRAGE_PLATFORM_LINUX
    // pthread_setname_np requires a null-terminated C string, max 15 chars + null.
    constexpr std::size_t kMaximumThreadNameLength = 15;
    char nameBuffer[kMaximumThreadNameLength + 1]{};
    name.copy(nameBuffer, kMaximumThreadNameLength);

    const int returnCode = pthread_setname_np(pthread_self(), nameBuffer);

    if (returnCode != 0)
        return ThreadControlResult::failure(
            "pthread_setname_np failed with code " + std::to_string(returnCode));

    return ThreadControlResult::success();
#else
    (void)name;
    return ThreadControlResult::success();  // no-op on non-Linux
#endif
}

// ---------------------------------------------------------------------------
// getAvailableCoreCount
//
// Returns the number of logical CPU cores available to this process.
// ---------------------------------------------------------------------------
[[nodiscard]] inline int getAvailableCoreCount()
{
#ifdef ARBITRAGE_PLATFORM_LINUX
    return static_cast<int>(sysconf(_SC_NPROCESSORS_ONLN));
#else
    return static_cast<int>(std::thread::hardware_concurrency());
#endif
}

// ---------------------------------------------------------------------------
// verifyCurrentThreadIsOnCore
//
// Reads /proc/self/status to confirm the calling thread is actually running
// on the expected core. Used in validation — not for the hot path.
// Returns the core the thread is currently on, or -1 if undetectable.
// ---------------------------------------------------------------------------
[[nodiscard]] inline int readCurrentThreadCoreAssignment()
{
#ifdef ARBITRAGE_PLATFORM_LINUX
    std::ifstream statusFile("/proc/self/status");
    std::string   lineContent;

    while (std::getline(statusFile, lineContent))
    {
        if (lineContent.rfind("Cpus_allowed_list:", 0) == 0)
        {
            // Format is "Cpus_allowed_list:\t<core>" or a range like "0-3"
            const std::size_t tabPosition = lineContent.find('\t');
            if (tabPosition != std::string::npos)
            {
                const std::string_view remainingText{
                    lineContent.data() + tabPosition + 1,
                    lineContent.size() - tabPosition - 1
                };
                int parsedCoreIndex = -1;
                const auto [parseEndPointer, parseErrorCode] = std::from_chars(
                    remainingText.data(),
                    remainingText.data() + remainingText.size(),
                    parsedCoreIndex
                );
                if (parseErrorCode == std::errc{})
                    return parsedCoreIndex;
                return -1;
            }
        }
    }
    return -1;
#else
    return -1;  // not detectable on non-Linux
#endif
}

}  // namespace arbitrage::platform
