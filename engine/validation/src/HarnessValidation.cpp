// HarnessValidation.cpp — Phase 0 end-to-end smoke test and self-measurement.
//
// Standalone binary (no GTest). Exercises every Phase 0 component and prints
// measured latency percentiles to stdout using std::printf/puts (never cout).
//
// Run:  ./harness_validation
//
// Loop structure (two separate loops to avoid L1 cache pollution):
//
//   Loop 1 — Pure SPSC baseline (1M iterations)
//     LatencyProbe around push+pop ONLY.  No recorder, no logger.
//     Recorder/logger calls dirty L1 with 1048-byte memsets and atomic ops,
//     which inflates p99.9/p99.99 when mixed into the same hot loop.
//     This loop gives the true ring speed baseline.
//
//   Loop 2 — Combined I/O load (1M recorder + 1K logger)
//     recordMessage() + logDebug() at full CPU speed.
//     Measures I/O throughput and total accounting.
//     No LatencyProbe — ring latency is not the thing being tested here.
//
//   Loop 3 — LatencyProbe overhead (100K empty probes)
//     Measures the two-rdtsc cost of the probe itself.
//
// Acceptance criteria (read from output):
//   SPSC round-trip p99 < 100 ns     (target < 30 ns on bare-metal x86)
//   LatencyProbe overhead p99 < 20 ns
//   Logger drops == 0
//   Recorder: written + dropped == 1,000,000
//   Replay: all written records recovered byte-for-byte

#include "harness/Harness.hpp"

#include <cstdio>
#include <cstring>
#include <memory>

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------

namespace {

void printSection(const char* sectionName)
{
    std::printf("\n[%s]\n", sectionName);
}

void printResult(bool passed, const char* passMessage, const char* failMessage)
{
    std::puts(passed ? passMessage : failMessage);
}

}  // namespace

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------

int main()
{
    using namespace arbitrage::harness;
    using namespace arbitrage::platform;

    std::puts("===================================================================");
    std::puts("  Phase 0 — Harness Validation");
    std::puts("===================================================================");

    // -----------------------------------------------------------------------
    // 1. Clock calibration
    // -----------------------------------------------------------------------
    printSection("CLOCK CALIBRATION");

    calibrateCpuClock();
    std::printf("  Measured TSC frequency: %.3f GHz\n",
                readCalibratedTscFrequencyGigahertz());

    // -----------------------------------------------------------------------
    // 2. CPU pinning + verification
    // -----------------------------------------------------------------------
    printSection("CPU PINNING");

    const int kPreferredCoreIndex = (getAvailableCoreCount() > 2) ? 2 : 0;
    const ThreadControlResult pinResult = pinCurrentThreadToCore(kPreferredCoreIndex);

    if (pinResult.succeeded)
    {
        std::printf("  Pinned to core %d: OK\n", kPreferredCoreIndex);
        const int verifiedCore = readCurrentThreadCoreAssignment();
        if (verifiedCore == kPreferredCoreIndex)
            std::printf("  /proc/self/status confirms core %d: OK\n", verifiedCore);
        else
            std::printf("  WARNING: /proc/self/status reports core %d (expected %d)\n",
                        verifiedCore, kPreferredCoreIndex);
    }
    else
    {
        std::printf("  WARNING: pinning to core %d failed (%s)\n",
                    kPreferredCoreIndex, pinResult.failureReason.c_str());
        std::puts("           Latency numbers will have more jitter — continuing.");
    }

    // -----------------------------------------------------------------------
    // 3. Start logger and recorder
    // -----------------------------------------------------------------------
    printSection("STARTING LOGGER AND RECORDER");

    // MarketDataRecorder embeds SpscRing<RawMessageRecord, 8192> (~8.5 MB).
    // Heap-allocate via unique_ptr — never place on the stack.
    auto logger   = std::make_unique<AsyncLogger>("/tmp/harness_validation.log");
    auto recorder = std::make_unique<MarketDataRecorder>("/tmp");

    logger->start();
    recorder->start();
    std::puts("  AsyncLogger:        started  →  /tmp/harness_validation.log");
    std::printf("  MarketDataRecorder: started  →  %s\n",
                std::string{ recorder->currentRecordingFilePath() }.c_str());

    // -----------------------------------------------------------------------
    // 4. Loop 1 — Pure SPSC latency baseline (1M iterations, no I/O)
    //
    // Recorder and logger are deliberately NOT called here.  Any call that
    // writes to a large struct (recordMessage zero-inits 1048 bytes) or
    // issues atomics will dirty the same cache sets as the ring slots,
    // adding artificial noise to p99.9 and p99.99.
    // -----------------------------------------------------------------------
    printSection("LOOP 1 — PURE SPSC BASELINE  (1,000,000 iterations, no I/O)");

    constexpr uint64_t kIterationCount = 1'000'000u;

    SpscRing<uint64_t, 1024u> spscRing;
    LatencyHistogram           spscHistogram{ "spsc_round_trip" };

    for (uint64_t iteration = 0u; iteration < kIterationCount; ++iteration)
    {
        LatencyProbe probe{ spscHistogram };
        static_cast<void>(spscRing.tryPush(iteration));
        uint64_t poppedValue;
        static_cast<void>(spscRing.tryPop(poppedValue));
    }

    std::puts("  Loop 1 complete.");

    // -----------------------------------------------------------------------
    // 5. Loop 2 — LatencyProbe overhead (100K empty probes)
    //
    // Run this immediately after Loop 1 while the CPU is still warm and
    // cache lines are hot from the pure ring loop.
    // -----------------------------------------------------------------------
    LatencyHistogram probeOverheadHistogram{ "probe_overhead" };
    constexpr uint64_t kOverheadSamples = 100'000u;
    for (uint64_t sampleIndex = 0u; sampleIndex < kOverheadSamples; ++sampleIndex)
    {
        LatencyProbe probe{ probeOverheadHistogram };
    }

    // -----------------------------------------------------------------------
    // 6. Loop 3 — Combined I/O load (1M recorder + 1K logger)
    //
    // Tests I/O throughput and accounting.  No LatencyProbe — ring latency
    // is not what is being tested here.
    // -----------------------------------------------------------------------
    printSection("LOOP 3 — COMBINED I/O LOAD  (1,000,000 recorder + 1,000 logger)");

    constexpr uint64_t kLogEveryNIterations = 1'000u;

    for (uint64_t iteration = 0u; iteration < kIterationCount; ++iteration)
    {
        recorder->recordMessage("synthetic_market_data_tick");

        if (iteration % kLogEveryNIterations == 0u)
            logger->logDebug("harness_validation_iteration");
    }

    std::puts("  Loop 3 complete.");

    // -----------------------------------------------------------------------
    // 7. Drain and close
    // -----------------------------------------------------------------------
    printSection("DRAINING AND CLOSING");
    recorder->stop();
    logger->stop();
    std::puts("  Both threads drained and joined.");

    // -----------------------------------------------------------------------
    // 8. SPSC round-trip latency results (from Loop 1 — pure baseline)
    // -----------------------------------------------------------------------
    printSection("SPSC ROUND-TRIP LATENCY  (1M samples — pure baseline)");
    std::printf("  p50:    %6lld ns\n",
                static_cast<long long>(spscHistogram.p50().nanoseconds));
    std::printf("  p95:    %6lld ns\n",
                static_cast<long long>(spscHistogram.p95().nanoseconds));
    std::printf("  p99:    %6lld ns\n",
                static_cast<long long>(spscHistogram.p99().nanoseconds));
    std::printf("  p99.9:  %6lld ns\n",
                static_cast<long long>(spscHistogram.p999().nanoseconds));
    std::printf("  p99.99: %6lld ns\n",
                static_cast<long long>(spscHistogram.p9999().nanoseconds));
    printResult(spscHistogram.p99().nanoseconds < 100,
                "  p99 < 100 ns: PASS",
                "  p99 >= 100 ns: WARNING (normal on loaded VMs — check hardware)");

    // -----------------------------------------------------------------------
    // 9. LatencyProbe overhead results (from Loop 2)
    // -----------------------------------------------------------------------
    printSection("LATENCYPROBE OVERHEAD  (100K empty probes)");
    std::printf("  p50:   %6lld ns\n",
                static_cast<long long>(probeOverheadHistogram.p50().nanoseconds));
    std::printf("  p99:   %6lld ns\n",
                static_cast<long long>(probeOverheadHistogram.p99().nanoseconds));
    std::printf("  p99.9: %6lld ns\n",
                static_cast<long long>(probeOverheadHistogram.p999().nanoseconds));
    printResult(probeOverheadHistogram.p99().nanoseconds < 20,
                "  p99 < 20 ns: PASS",
                "  p99 >= 20 ns: WARNING (LTO may be disabled or CPU is throttled)");

    // -----------------------------------------------------------------------
    // 10. Logger accounting (from Loop 3)
    // -----------------------------------------------------------------------
    printSection("LOGGER ACCOUNTING");
    {
        constexpr uint64_t kExpectedLogCalls = kIterationCount / kLogEveryNIterations;
        const uint64_t     droppedLogs       = logger->droppedLogCount();
        std::printf("  Calls made: %llu\n",
                    static_cast<unsigned long long>(kExpectedLogCalls));
        std::printf("  Dropped:    %llu\n",
                    static_cast<unsigned long long>(droppedLogs));
        printResult(droppedLogs == 0u,
                    "  Zero drops: PASS",
                    "  WARNING: some log records dropped (ring was saturated)");
    }

    // -----------------------------------------------------------------------
    // 11. Recorder accounting (from Loop 3)
    // -----------------------------------------------------------------------
    printSection("RECORDER ACCOUNTING");
    {
        const uint64_t written = recorder->recordsWrittenCount();
        const uint64_t dropped = recorder->droppedMessageCount();
        std::printf("  Calls made: %llu\n",
                    static_cast<unsigned long long>(kIterationCount));
        std::printf("  Written:    %llu\n", static_cast<unsigned long long>(written));
        std::printf("  Dropped:    %llu\n", static_cast<unsigned long long>(dropped));
        printResult(written + dropped == kIterationCount,
                    "  Total accounting (written + dropped == sent): PASS",
                    "  FAIL: silent record loss detected");
        printResult(dropped == 0u,
                    "  Zero drops: PASS",
                    "  WARNING: drops occurred (ring saturated — expected at max CPU speed on WSL2)");
    }

    // -----------------------------------------------------------------------
    // 12. Replay verification
    // -----------------------------------------------------------------------
    printSection("REPLAY VERIFICATION");
    {
        const std::string recordingPath{ recorder->currentRecordingFilePath() };
        std::printf("  Opening: %s\n", recordingPath.c_str());

        MarketDataReplayReader replayReader{ recordingPath };
        const uint64_t totalOnDisk = replayReader.totalRecordCount();
        std::printf("  Records on disk: %llu\n",
                    static_cast<unsigned long long>(totalOnDisk));

        printResult(totalOnDisk == recorder->recordsWrittenCount(),
                    "  Disk count matches recordsWrittenCount(): PASS",
                    "  FAIL: disk record count does not match recorder counter");

        constexpr std::string_view kExpectedPayload = "synthetic_market_data_tick";
        uint64_t mismatchCount = 0u;
        uint64_t verifiedCount = 0u;

        RawMessageRecord record{};
        while (replayReader.readNextRecord(record))
        {
            if (record.messageLengthBytes != static_cast<uint32_t>(kExpectedPayload.size()) ||
                std::memcmp(record.rawMessageBytes,
                            kExpectedPayload.data(),
                            kExpectedPayload.size()) != 0)
            {
                ++mismatchCount;
            }
            ++verifiedCount;
        }

        std::printf("  Records verified: %llu\n",
                    static_cast<unsigned long long>(verifiedCount));
        printResult(mismatchCount == 0u,
                    "  Byte-for-byte content check: PASS",
                    "  FAIL: one or more records have mismatched content");
    }

    // -----------------------------------------------------------------------
    std::puts("");
    std::puts("===================================================================");
    std::puts("  Phase 0 COMPLETE");
    std::puts("===================================================================");

    return 0;
}

