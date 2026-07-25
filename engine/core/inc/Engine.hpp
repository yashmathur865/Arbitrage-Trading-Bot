#pragma once

// Engine.hpp — top-level composition root for the Phase 2 book engine.
//
// Wiring:
//   initializeHarness()  ← global logger + recorder (Phase 0 facade)
//   HotRing              ← SpscRing<DepthUpdate, 4096> (bridge between threads)
//   HotThread            ← pinned book consumer (core hotThreadCoreIndex)
//   IoThread             ← pinned producer (core ioThreadCoreIndex)
//
// start() blocks until SIGINT / SIGTERM / stop() is called.
// stop() drains both threads in the correct order and shuts down the harness.

#include "core/inc/HotThread.hpp"
#include "core/inc/IoThread.hpp"

#include <memory>
#include <string>

namespace arbitrage::core {

struct EngineConfig
{
    std::string logOutputPath;
    std::string recordingOutputDirectory;
    int         ioThreadCoreIndex  = 2;
    int         hotThreadCoreIndex = 1;
};

// ---------------------------------------------------------------------------
class Engine
{
public:
    explicit Engine(const EngineConfig& config);
    ~Engine();

    Engine(const Engine&)            = delete;
    Engine& operator=(const Engine&) = delete;

    // Initialises the harness, pins all threads, starts the I/O pipeline, and
    // blocks until a stop signal (SIGINT / SIGTERM) or stop() is called.
    void start();

    // Signals both threads to stop, drains them in order, then shuts down the
    // harness.  Safe to call from a signal handler (sets an atomic flag only).
    void stop() noexcept;

    // -----------------------------------------------------------------------
    // Metrics — valid only after stop() returns (threads joined, values final).
    // -----------------------------------------------------------------------
    [[nodiscard]] uint64_t totalFramesReceived()               const noexcept;
    [[nodiscard]] uint64_t totalGapsDetected()                  const noexcept;
    [[nodiscard]] uint64_t totalReconnects()                    const noexcept;
    [[nodiscard]] uint64_t totalDroppedFrames()                 const noexcept;
    [[nodiscard]] uint64_t totalUpdatesConsumed()               const noexcept;
    [[nodiscard]] uint64_t totalSynchronizedUpdatesApplied()    const noexcept;

    // Latency snapshots captured inside stop() while thread TLS is still valid.
    // Do NOT call the histogram .p50() etc. directly after stop() — the recording
    // thread's TLS is freed when it exits and the pointers inside the histogram
    // become dangling.
    struct LatencySnapshot {
        int64_t p50Nanoseconds  = 0;
        int64_t p99Nanoseconds  = 0;
        int64_t p999Nanoseconds = 0;
    };
    [[nodiscard]] LatencySnapshot receiveToRingSnapshot()  const noexcept;
    [[nodiscard]] LatencySnapshot parseSnapshot()           const noexcept;
    [[nodiscard]] LatencySnapshot ioToHotSnapshot()         const noexcept;
    [[nodiscard]] LatencySnapshot ringToBookSnapshot()      const noexcept;
    [[nodiscard]] LatencySnapshot bookApplySnapshot()       const noexcept;

    // Most recent top-of-book across all three symbols.
    // Valid only after stop() returns.
    [[nodiscard]] arbitrage::book::CrossRateSnapshot latestCrossRateSnapshot() const noexcept;

private:
    EngineConfig config_;

    // Heap-allocated: contains large embedded ring buffers.
    std::unique_ptr<IoThread::HotRing> hotRing_;
    std::unique_ptr<HotThread>         hotThread_;
    std::unique_ptr<IoThread>          ioThread_;

    std::atomic<bool> stopRequested_{ false };
    bool              started_{ false };

    // Latency snapshots filled by printSummary() while thread TLS is valid.
    // mutable: printSummary() is const (it only reads engine state) but must
    // write these for IngestValidation to read them safely after stop().
    mutable LatencySnapshot   receiveToRingSnapshot_;
    mutable LatencySnapshot   parseSnapshot_;
    mutable LatencySnapshot   ioToHotSnapshot_;
    mutable LatencySnapshot   ringToBookSnapshot_;
    mutable LatencySnapshot   bookApplySnapshot_;

    void printSummary() const noexcept;
};

}  // namespace arbitrage::core
