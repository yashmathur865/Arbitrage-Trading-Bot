#include <gtest/gtest.h>

#include "harness/Harness.hpp"

#include <array>
#include <thread>

using namespace arbitrage::harness;

TEST(Harness, ShutdownIsIdempotentAndAllowsReinitialization)
{
    shutdownHarness();
    auto& histogram = globalHistogram("persistent_histogram_across_harness_sessions");
    for (int sessionIndex = 0; sessionIndex < 2; ++sessionIndex)
    {
        initializeHarness("/tmp/arbitrage_harness_lifecycle.log", "/tmp");
        getGlobalLogger().logInfo("session_started");
        getGlobalRecorder().recordMessage("session_record");
        shutdownHarness();
        shutdownHarness();
        EXPECT_EQ(&globalHistogram("persistent_histogram_across_harness_sessions"), &histogram);
    }
}

TEST(Harness, AccessorsRejectUseAfterShutdown)
{
    shutdownHarness();
    ASSERT_DEATH({ static_cast<void>(getGlobalLogger()); }, "harness is not initialized");
    ASSERT_DEATH({ static_cast<void>(getGlobalRecorder()); }, "harness is not initialized");
}

TEST(Harness, DuplicateInitializationIsRejected)
{
    ASSERT_DEATH(
    {
        initializeHarness("/tmp/arbitrage_harness_duplicate.log", "/tmp");
        initializeHarness("/tmp/arbitrage_harness_duplicate.log", "/tmp");
    }, "already initialized");
}

TEST(Harness, ConcurrentLongNameLookupsReturnOneStableHistogram)
{
    constexpr std::string_view kName = "histogram_name_longer_than_short_string_optimization_capacity";
    std::array<LatencyHistogram*, 4> results{};
    std::array<std::thread, 4> workers;
    for (std::size_t workerIndex = 0; workerIndex < workers.size(); ++workerIndex)
    {
        workers[workerIndex] = std::thread([&, workerIndex]()
        {
            for (int lookupIndex = 0; lookupIndex < 100; ++lookupIndex)
                results[workerIndex] = &globalHistogram(kName);
        });
    }
    for (auto& worker : workers)
        worker.join();
    for (auto* result : results)
        EXPECT_EQ(result, &globalHistogram(kName));
    EXPECT_EQ(results[0]->name(), kName);
}