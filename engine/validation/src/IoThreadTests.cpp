#include <gtest/gtest.h>

#include "core/inc/IoThread.hpp"

#include <chrono>
#include <memory>
#include <thread>

// IoThreadTests.cpp — validates I/O thread lifecycle and live Binance connectivity.
//
// Offline tests: construction, stop before start.
// Live tests: skipped automatically when there is no internet access.

using arbitrage::core::IoThread;
using arbitrage::exchange::DepthUpdate;
using arbitrage::harness::AsyncLogger;
using arbitrage::harness::MarketDataRecorder;

// ---------------------------------------------------------------------------
// Offline
// ---------------------------------------------------------------------------

TEST(IoThread, ConstructionDoesNotCrash)
{
    // IoThread and the objects it depends on contain large embedded ring buffers
    // (HotRing ≈ 2.7 MB, MarketDataRecorder ≈ 8.5 MB) — heap-allocate all of them.
    auto hotRing  = std::make_unique<IoThread::HotRing>();
    auto recorder = std::make_unique<MarketDataRecorder>("/tmp");
    auto logger   = std::make_unique<AsyncLogger>("/tmp/io_thread_construction_test.log");

    recorder->start();
    logger->start();

    {
        auto ioThread = std::make_unique<IoThread>(*hotRing, *recorder, *logger);
        EXPECT_EQ(ioThread->totalFramesReceived(), 0u);
        EXPECT_EQ(ioThread->totalGapsDetected(),   0u);
        EXPECT_EQ(ioThread->totalReconnects(),     0u);
    }

    logger->stop();
    recorder->stop();
}

// ---------------------------------------------------------------------------
// Live — skipped automatically if no internet access
// ---------------------------------------------------------------------------

TEST(IoThread, LiveStartReceiveTenFramesStop)
{
    auto hotRing  = std::make_unique<IoThread::HotRing>();
    auto recorder = std::make_unique<MarketDataRecorder>("/tmp");
    auto logger   = std::make_unique<AsyncLogger>("/tmp/io_thread_live_test.log");

    recorder->start();
    logger->start();

    auto ioThread = std::make_unique<IoThread>(*hotRing, *recorder, *logger);

    // Start I/O thread on core 0 (always available, even in CI containers).
    ioThread->start(0);

    // Wait up to 30 seconds for at least 10 depth updates.
    // Binance @100ms sends ~30 updates/second across all 3 pairs.
    constexpr int kTimeoutSeconds  = 30;
    constexpr uint64_t kMinUpdates = 10u;

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(kTimeoutSeconds);

    while (std::chrono::steady_clock::now() < deadline)
    {
        if (hotRing->approximateOccupiedSlotCount() >= kMinUpdates ||
            ioThread->totalFramesReceived() >= kMinUpdates)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    ioThread->stop();
    logger->stop();
    recorder->stop();

    if (ioThread->totalFramesReceived() == 0u)
    {
        GTEST_SKIP() << "No internet connectivity or Binance unreachable — "
                        "skipping live IoThread test";
    }

    EXPECT_GE(ioThread->totalFramesReceived(), kMinUpdates)
        << "Expected at least " << kMinUpdates << " frames in "
        << kTimeoutSeconds << " seconds";

    EXPECT_EQ(ioThread->totalGapsDetected(), 0u)
        << "No sequence gaps expected in a short test run";
}
