#include <gtest/gtest.h>

#include "core/inc/Engine.hpp"
#include "core/inc/HotThread.hpp"
#include "exchange/inc/BinanceDepthParser.hpp"
#include "exchange/inc/BinanceBookSynchronizer.hpp"
#include "exchange/inc/BinanceTypes.hpp"
#include "harness/Harness.hpp"

#include <chrono>
#include <cstring>
#include <memory>
#include <thread>

// IngestUnitTests.cpp — offline integration tests for the full Phase 1 pipeline.
//
// Exercises multiple components working together without any network connection.
// Complements the individual component tests in BinanceDepthParserTests.cpp,
// BinanceBookSynchronizerTests.cpp, IoThreadTests.cpp, etc.

using namespace arbitrage::exchange;
using namespace arbitrage::harness;
using namespace arbitrage::core;

// Canonical BTCUSDT combined-stream frame (same fixture as BinanceDepthParserTests).
static constexpr std::string_view kBtcUsdtFrame =
    R"({"stream":"btcusdt@depth@100ms","data":{"e":"depthUpdate","E":1753286400000,"s":"BTCUSDT","U":1000000,"u":1000010,"b":[["50000.01","1.50000"],["49999.99","0.25000"]],"a":[["50001.00","0.75000"],["50002.00","2.00000"]]}})";

static std::span<const uint8_t> asBytes(std::string_view sv) noexcept
{
    return { reinterpret_cast<const uint8_t*>(sv.data()), sv.size() };
}

// ---------------------------------------------------------------------------
// Fixture: calibrate the TSC once for all tests in this file.
// ---------------------------------------------------------------------------

class IngestIntegrationTest : public ::testing::Test
{
protected:
    static void SetUpTestSuite()
    {
        calibrateCpuClock();
    }
};

// ---------------------------------------------------------------------------
// Parse → Synchronize pipeline (offline)
// ---------------------------------------------------------------------------

TEST_F(IngestIntegrationTest, ParsedFramePassesThroughSyncStateмашине)
{
    // Parse a JSON depth-update frame into a DepthUpdate struct.
    BinanceDepthParser parser;
    DepthUpdate        depthUpdate{};

    const ParseResult parseResult = parser.parseFrame(asBytes(kBtcUsdtFrame), depthUpdate);
    ASSERT_EQ(parseResult, ParseResult::Success) << parseResultToString(parseResult);

    EXPECT_EQ(depthUpdate.symbolId,      SymbolId::BtcUsdt);
    EXPECT_EQ(depthUpdate.firstUpdateId, 1'000'000u);
    EXPECT_EQ(depthUpdate.finalUpdateId, 1'000'010u);
    EXPECT_EQ(depthUpdate.bidLevelCount, 2u);

    // Feed the parsed update through the synchronizer.
    // onSnapshot(0) with empty buffer → Synchronized, lastFinalUpdateId=0.
    // isInitialSync_=true → first update with U=1000000 > 1 is a true gap
    // relative to lastFinalUpdateId=0... wait, U=1000000, lastFinalUpdateId=0.
    // That triggers SnapshotStale (U > lastFinalUpdateId+1).
    // Use a snapshot that covers up to the update's U-1.
    BinanceBookSynchronizer synchronizer{ SymbolId::BtcUsdt };
    synchronizer.onConnected();

    // Snapshot at 999999 → lastFinalUpdateId=999999, isInitialSync_=true.
    synchronizer.onSnapshot(999'999u);
    ASSERT_EQ(synchronizer.syncState(), SyncState::Synchronized);

    // First live update: U=1000000 <= 999999+1=1000000 AND u=1000010 >= 1000000
    // → valid splice.
    const bool forwarded = synchronizer.onUpdate(depthUpdate);
    EXPECT_TRUE(forwarded)
        << "Parsed BTCUSDT frame must be forwarded after correct snapshot";
    EXPECT_EQ(depthUpdate.isSynchronized, 1u);
    EXPECT_EQ(synchronizer.syncState(), SyncState::Synchronized);
}

TEST_F(IngestIntegrationTest, ThreeSuccessiveUpdatesArrivingInOrder)
{
    // Verify that strict sequential ordering is maintained through 3 live updates.
    BinanceDepthParser        parser;
    BinanceBookSynchronizer   synchronizer{ SymbolId::BtcUsdt };

    synchronizer.onConnected();
    synchronizer.onSnapshot(999u);

    // Build 3 synthetic frames with consecutive IDs.
    const char* frames[] = {
        R"({"stream":"btcusdt@depth@100ms","data":{"e":"depthUpdate","E":1000,"s":"BTCUSDT","U":1000,"u":1005,"b":[["50000.00","1.00000"]],"a":[]}})",
        R"({"stream":"btcusdt@depth@100ms","data":{"e":"depthUpdate","E":1001,"s":"BTCUSDT","U":1006,"u":1010,"b":[["50001.00","0.50000"]],"a":[]}})",
        R"({"stream":"btcusdt@depth@100ms","data":{"e":"depthUpdate","E":1002,"s":"BTCUSDT","U":1011,"u":1015,"b":[],"a":[["50002.00","0.25000"]]}})",
    };

    uint64_t totalForwarded = 0u;
    for (const char* frameJson : frames)
    {
        DepthUpdate update{};
        const std::string_view frameView{ frameJson };
        static_cast<void>(parser.parseFrame(asBytes(frameView), update));
        if (synchronizer.onUpdate(update))
            ++totalForwarded;
    }

    EXPECT_EQ(totalForwarded, 3u)
        << "All 3 consecutive updates must be forwarded";
    EXPECT_EQ(synchronizer.syncState(), SyncState::Synchronized);
}

// ---------------------------------------------------------------------------
// Parse → ring push → HotThreadStub pop (offline)
// ---------------------------------------------------------------------------

TEST_F(IngestIntegrationTest, HotThreadPopsUpdatesFromRing)
{
    // Push synthetic DepthUpdates to the ring and verify HotThread drains them.
    // This exercises the full producer→ring→consumer path offline.

    auto hotRing  = std::make_unique<HotThread::HotRing>();
    auto hotThread = std::make_unique<HotThread>(*hotRing);
    hotThread->start(0);

    constexpr uint64_t kUpdateCount = 100u;
    for (uint64_t updateIndex = 0u; updateIndex < kUpdateCount; ++updateIndex)
    {
        DepthUpdate update{};
        update.symbolId              = SymbolId::BtcUsdt;
        update.isSynchronized        = 1u;
        update.receiveTimestampTicks = readCurrentTimestamp().ticks;
        update.firstUpdateId         = updateIndex * 10u + 1u;
        update.finalUpdateId         = updateIndex * 10u + 10u;
        update.bidLevelCount         = 0u;
        update.askLevelCount         = 0u;

        while (!hotRing->tryPush(update))
            std::this_thread::yield();
    }

    // Allow the thread to drain.
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(500);
    while (hotThread->totalUpdatesApplied() < kUpdateCount &&
           std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));

    hotThread->stop();

    EXPECT_EQ(hotThread->totalUpdatesApplied(), kUpdateCount)
        << "HotThread must consume all " << kUpdateCount << " updates";
    EXPECT_EQ(hotThread->totalSynchronizedUpdatesApplied(), kUpdateCount)
        << "All updates had isSynchronized == 1";
}

TEST_F(IngestIntegrationTest, HotThreadStartAndStopDoNotCrash)
{
    auto hotRing  = std::make_unique<HotThread::HotRing>();
    auto hotThread = std::make_unique<HotThread>(*hotRing);
    hotThread->start(0);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    hotThread->stop();

    EXPECT_EQ(hotThread->totalUpdatesApplied(), 0u)
        << "No updates pushed — applied count must be 0";
}

// ---------------------------------------------------------------------------
// Engine construction (offline — does not call start())
// ---------------------------------------------------------------------------

TEST(Engine, ConstructionDoesNotCrash)
{
    // Verify the Engine can be constructed with a valid config without starting.
    const EngineConfig config{
        "/tmp/engine_construction_test.log",
        "/tmp",
        2,  // ioThreadCoreIndex
        4,  // hotThreadCoreIndex (physical core 2; isolated from main thread on physical core 0)
    };

    Engine engine{ config };
    // Just constructing it must not crash.  start() is not called here.
}
