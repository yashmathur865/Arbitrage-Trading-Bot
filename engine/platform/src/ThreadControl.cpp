#include "platform/inc/ThreadControl.hpp"

#include <string>

#ifdef ARBITRAGE_PLATFORM_LINUX
    #include <pthread.h> 
    // pthread_setaffinity_np pthread_setschedparam pthread_setname_np

    #include <sched.h>
    //cpu_set_t: The data type representing a bitmask of CPU cores (used to specify which cores a thread is allowed to run on).
    // CPU_ZERO(&coreAffinityMask) and CPU_SET(coreIndex, &coreAffinityMask): Macros used to clear the CPU mask and toggle the specific bit for the target core.
    // struct sched_param: The configuration struct containing .sched_priority (used to set the priority level).
    // SCHED_FIFO: The constant representing the real-time First-In, First-Out thread scheduling policy. 

    #include <unistd.h>
    // sysconf(...): A POSIX system call used to query system-level runtime configuration and hardware limits.
    // _SC_NPROCESSORS_ONLN: The configuration flag passed to sysconf to query the number of online/available CPU cores dynamically at runtime (sysconf(_SC_NPROCESSORS_ONLN)).

    #include <fstream>
    #include <charconv>
    // Introduced in C++17, <charconv> provides low-level, high-performance, non-allocating string-to-number and number-to-string parsing primitives.

    // In this file, it provides:

    // std::from_chars: Used inside readCurrentThreadCoreAssignment() to parse the core number directly out of the text read from /proc/thread-self/status.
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

    //What is cpu_set_t?
    // It is essentially an array of unsigned long integers representing an array of bits (usually 1024 bits wide). Each bit corresponds directly to a CPU core index:
    // Bit 0 = Core 0
    // Bit 1 = Core 1
    cpu_set_t coreAffinityMask;

    CPU_ZERO(&coreAffinityMask);
    // Clears the entire mask, setting every single bit to 0.
    // [0, 0, 0, 0, 0, 0, 0, 0]

    CPU_SET(coreIndex, &coreAffinityMask);
    // Sets the bit corresponding to coreIndex to 1, allowing the thread to run on that core.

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
    //In Linux, threads are divided into two main classes:
    // Normal threads (SCHED_OTHER / SCHED_IDLE / SCHED_BATCH): Use standard "nice" values ranging from $-20$ (highest) to $+19$ (lowest). Internally, these have a static priority of 0.
    // Real-time threads (SCHED_FIFO / SCHED_RR): Use real-time priorities ranging strictly from 1 (lowest real-time priority) to 99 (highest real-time priority).
    constexpr int kMinimumRealtimePriority = 1;
    constexpr int kMaximumRealtimePriority = 99;

    if (priorityLevel < kMinimumRealtimePriority || priorityLevel > kMaximumRealtimePriority)
        return ThreadControlResult::failure(
            "Priority level must be between " +
            std::to_string(kMinimumRealtimePriority) + " and " +
            std::to_string(kMaximumRealtimePriority));

    //struct sched_param: A standard POSIX struct defined in <sched.h>
    // Contains at least one member:
    // int sched_priority: The priority of the thread for real-time scheduling policies.
    sched_param schedulingParameters{};
    schedulingParameters.sched_priority = priorityLevel;


    //SCHED_FIFO (First-In, First-Out Real-Time Policy):
    // How standard scheduling works (SCHED_OTHER): The kernel assigns time-slices (quanta) to threads. When a thread's time slice expires, a timer interrupt fires, pausing the thread so other threads can run.
    // How SCHED_FIFO works: Time-slicing is completely disabled. Once a SCHED_FIFO thread starts running on a CPU core, the Linux kernel will never kick it off or pause it to run any regular process. It will monopolize that CPU core until:
    // It voluntarily sleeps or blocks (e.g., calls sleep or waits on a network socket).
    // It yields the processor via sched_yield().
    // Another real-time thread with a strictly higher priority (e.g., priority 2 vs priority 1) needs the core.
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
    //Strict Linux Rule: If you pass a string of 16 characters or longer (excluding null termination) to pthread_setname_np(), the Linux kernel will reject the call and return error code ERANGE (Result too large).
    constexpr std::size_t kMaximumThreadNameLength = 15;
    char nameBuffer[kMaximumThreadNameLength + 1]{};
    name.copy(nameBuffer, kMaximumThreadNameLength);

    // Sets the thread name in /proc/<pid>/task/<tid>/comm.
    // Tools like top -H, htop, perf, and gdb immediately pick up this name, making debugging clean and straightforward.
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
    std::ifstream statusFile("/proc/thread-self/status");
    std::string   lineContent;

    while (std::getline(statusFile, lineContent))
    {
        if (lineContent.rfind("Cpus_allowed_list:", 0) == 0)
        {
            // Example line in /proc/thread-self/status:
            // Cpus_allowed_list:	2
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
                if (parseErrorCode == std::errc{} &&
                    parseEndPointer == remainingText.data() + remainingText.size() &&
                    parsedCoreIndex >= 0)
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
