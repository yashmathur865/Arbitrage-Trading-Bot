#include <gtest/gtest.h>
#include "platform/inc/ThreadControl.hpp"

#include <thread>

#ifdef ARBITRAGE_PLATFORM_LINUX
#include <pthread.h>
#include <sched.h>
#endif

// ThreadControlTests.cpp — validates CPU pinning, scheduling, and naming wrappers.

using namespace arbitrage::platform;

// ---------------------------------------------------------------------------
// Core count
// ---------------------------------------------------------------------------

TEST(ThreadControl, GetAvailableCoreCountReturnsPositiveValue)
{
    const int coreCount = getAvailableCoreCount();
    EXPECT_GT(coreCount, 0) << "Expected at least one CPU core";
}

// ---------------------------------------------------------------------------
// CPU pinning
// ---------------------------------------------------------------------------

TEST(ThreadControl, PinCurrentThreadToCore0Succeeds)
{
    const auto result = pinCurrentThreadToCore(0);
    EXPECT_TRUE(result.succeeded) << result.failureReason;
}

TEST(ThreadControl, PinToNegativeCoreIndexIsRejected)
{
    const auto result = pinCurrentThreadToCore(-1);
    EXPECT_FALSE(result.succeeded)
        << "Negative core index should be rejected, but was accepted";
}

TEST(ThreadControl, PinToOutOfRangeCoreIndexIsRejected)
{
    const int impossiblyHighCoreIndex = 9999;
    const auto result = pinCurrentThreadToCore(impossiblyHighCoreIndex);
    EXPECT_FALSE(result.succeeded)
        << "Core index beyond available count should be rejected";
}

// ---------------------------------------------------------------------------
// Core assignment verification
// ---------------------------------------------------------------------------

TEST(ThreadControl, CoreAssignmentAfterPinToCore0)
{
    const auto pinResult = pinCurrentThreadToCore(0);
    ASSERT_TRUE(pinResult.succeeded) << pinResult.failureReason;

    const int assignedCore = readCurrentThreadCoreAssignment();

#ifdef ARBITRAGE_PLATFORM_LINUX
    EXPECT_EQ(assignedCore, 0);
#else
    EXPECT_EQ(assignedCore, -1) << "Non-Linux: always returns -1 (stub)";
#endif
}

#ifdef ARBITRAGE_PLATFORM_LINUX
TEST(ThreadControl, WorkerReadsItsOwnAffinityInsteadOfMainThreadAffinity)
{
    cpu_set_t mainAffinity;
    ASSERT_EQ(pthread_getaffinity_np(pthread_self(), sizeof(mainAffinity), &mainAffinity), 0);

    int assignedCore = -1;
    int workerCore = -1;
    std::thread worker([&]()
    {
        const int coreCount = getAvailableCoreCount();
        for (int candidateCore = 0; candidateCore < coreCount && candidateCore < CPU_SETSIZE;
             ++candidateCore)
        {
            if (CPU_ISSET(candidateCore, &mainAffinity))
                continue;
            if (pinCurrentThreadToCore(candidateCore).succeeded)
            {
                workerCore = candidateCore;
                assignedCore = readCurrentThreadCoreAssignment();
                break;
            }
        }
    });
    worker.join();

    if (workerCore < 0)
        GTEST_SKIP() << "No permitted CPU outside the main thread's affinity mask";
    EXPECT_EQ(assignedCore, workerCore);
}

TEST(ThreadControl, MultipleAllowedCpusDoNotCountAsSingleCoreAssignment)
{
    int assignedCore = 0;
    bool multipleCpusAllowed = false;
    std::thread worker([&]()
    {
        const int coreCount = getAvailableCoreCount();
        int firstCore = -1;
        for (int candidateCore = 0; candidateCore < coreCount && candidateCore < CPU_SETSIZE;
             ++candidateCore)
        {
            if (!pinCurrentThreadToCore(candidateCore).succeeded)
                continue;
            if (firstCore < 0)
            {
                firstCore = candidateCore;
                continue;
            }

            cpu_set_t multipleCoreAffinity;
            CPU_ZERO(&multipleCoreAffinity);
            CPU_SET(firstCore, &multipleCoreAffinity);
            CPU_SET(candidateCore, &multipleCoreAffinity);
            if (pthread_setaffinity_np(pthread_self(), sizeof(multipleCoreAffinity),
                                       &multipleCoreAffinity) == 0)
            {
                multipleCpusAllowed = true;
                assignedCore = readCurrentThreadCoreAssignment();
                break;
            }
        }
    });
    worker.join();

    if (!multipleCpusAllowed)
        GTEST_SKIP() << "Fewer than two permitted CPUs";
    EXPECT_EQ(assignedCore, -1);
}
#endif

// ---------------------------------------------------------------------------
// Thread naming
// ---------------------------------------------------------------------------

TEST(ThreadControl, SetCurrentThreadNameSucceeds)
{
    const auto result = setCurrentThreadName("test_thread");
    EXPECT_TRUE(result.succeeded) << result.failureReason;
}

TEST(ThreadControl, SetCurrentThreadNameWithExactlyFifteenCharacters)
{
    // Linux thread name limit is 15 characters + null terminator.
    // Exactly 15 chars must succeed without truncation errors.
    const auto result = setCurrentThreadName("exactly_15chars");
    EXPECT_TRUE(result.succeeded) << result.failureReason;
}

TEST(ThreadControl, SetCurrentThreadNameLongerThanFifteenCharactersSilentlyTruncates)
{
    // Names longer than 15 chars are truncated by the OS — not an error.
    const auto result = setCurrentThreadName("this_name_is_way_too_long_for_linux");
    EXPECT_TRUE(result.succeeded)
        << "Long name should be silently truncated, not rejected: " << result.failureReason;
}

// ---------------------------------------------------------------------------
// Real-time scheduling (may require elevated privileges — acceptable to skip)
// ---------------------------------------------------------------------------

TEST(ThreadControl, SetRealtimePriorityReportsResultClearly)
{
    const auto result = setCurrentThreadToRealtimePriority(10);
    // Success means we have CAP_SYS_NICE. Failure is also acceptable in WSL2
    // without elevated privileges. Either way, the function must not crash.
    if (!result.succeeded)
        GTEST_SKIP() << "CAP_SYS_NICE not available: " << result.failureReason;
}

TEST(ThreadControl, SetRealtimePriorityBelowMinimumIsRejected)
{
    const auto result = setCurrentThreadToRealtimePriority(0);
    EXPECT_FALSE(result.succeeded)
        << "Priority 0 is below the SCHED_FIFO minimum of 1 — should be rejected";
}

TEST(ThreadControl, SetRealtimePriorityAboveMaximumIsRejected)
{
    const auto result = setCurrentThreadToRealtimePriority(100);
    EXPECT_FALSE(result.succeeded)
        << "Priority 100 is above the SCHED_FIFO maximum of 99 — should be rejected";
}
