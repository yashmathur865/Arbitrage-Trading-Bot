#include "platform/inc/ThreadControl.hpp"

#include <string>

#ifdef ARBITRAGE_PLATFORM_LINUX
    #include <pthread.h>
    #include <sched.h>
    #include <unistd.h>
    #include <fstream>
    #include <charconv>
#else
    #include <thread>
#endif

namespace arbitrage::platform {

ThreadControlResult pinCurrentThreadToCore(int coreIndex)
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
    return ThreadControlResult::success();
#endif
}

ThreadControlResult setCurrentThreadToRealtimePriority(int priorityLevel)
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
    return ThreadControlResult::success();
#endif
}

ThreadControlResult setCurrentThreadName(std::string_view name)
{
#ifdef ARBITRAGE_PLATFORM_LINUX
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
    return ThreadControlResult::success();
#endif
}

int getAvailableCoreCount()
{
#ifdef ARBITRAGE_PLATFORM_LINUX
    return static_cast<int>(sysconf(_SC_NPROCESSORS_ONLN));
#else
    return static_cast<int>(std::thread::hardware_concurrency());
#endif
}

int readCurrentThreadCoreAssignment()
{
#ifdef ARBITRAGE_PLATFORM_LINUX
    std::ifstream statusFile("/proc/self/status");
    std::string   lineContent;

    while (std::getline(statusFile, lineContent))
    {
        if (lineContent.rfind("Cpus_allowed_list:", 0) == 0)
        {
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
    return -1;
#endif
}

}  // namespace arbitrage::platform
