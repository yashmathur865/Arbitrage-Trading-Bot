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
#include "strategy/inc/TriangularOpportunity.hpp"

#include <memory>
#include <string>

// Forward declaration: avoids pulling the broker stack into every Engine consumer.
namespace arbitrage::broker { class LiveBroker; }
namespace arbitrage::exchange { class ExchangeRulesGuard; }

namespace arbitrage::core {

struct EngineConfig
{
    std::string logOutputPath;
    std::string recordingOutputDirectory;
    // Core assignment rationale (i5-1135G7, 4 physical × 2 HT = 8 logical):
    //   Main/owner thread → core 0  (physical 0, HT sibling: 1)
    //   I/O thread        → core 2  (physical 1, HT sibling: 3)
    //   Hot thread        → core 4  (physical 2, HT sibling: 5) — isolated from main thread
    //
    // Hot thread MUST NOT share a physical core with the main thread (core 0/1)
    // because HT siblings share L1/L2, branch predictor and execution ports.
    // The main thread's 100ms sleep loop would pollute hot-thread cache lines.
    //
    // Putting I/O (2) and hot (4) on separate physical cores means ring data
    // travels via L3 (~10 ns). Acceptable for 100ms event rates; Phase C can
    // reassign them to HT siblings (2+3) if L3 latency becomes measurable.
    int ioThreadCoreIndex  = 2;
    int hotThreadCoreIndex = 4;

    // Optional live broker wired into the hot thread.
    // When non-null, every profitable signal is queued to the broker's
    // OrderIoThread via a non-blocking SPSC ring push.
    arbitrage::broker::LiveBroker* liveBroker_{ nullptr };

    // Optional rules guard: the I/O thread reports depth data finer than the
    // process precision to it, which closes the trading gate.
    arbitrage::exchange::ExchangeRulesGuard* rulesGuard_{ nullptr };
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

    // Attach a live broker before calling start().
    // The HotThread will call broker->attemptTrade() for every profitable signal
    // and drain results via broker->processCompletedAttempts() on each tick.
    void setBroker(arbitrage::broker::LiveBroker* broker) noexcept;

    // Attach the rules guard before calling start(): the I/O thread reports
    // depth data finer than the process precision to it.
    void setRulesGuard(arbitrage::exchange::ExchangeRulesGuard* guard) noexcept;

    // -----------------------------------------------------------------------
    // Metrics — valid only after stop() returns (threads joined, values final).
    // -----------------------------------------------------------------------
    [[nodiscard]] uint64_t totalFramesReceived()               const noexcept;
    [[nodiscard]] uint64_t totalGapsDetected()                  const noexcept;
    [[nodiscard]] uint64_t totalReconnects()                    const noexcept;
    [[nodiscard]] uint64_t totalDroppedFrames()                 const noexcept;
    [[nodiscard]] uint64_t totalUpdatesConsumed()               const noexcept;
    [[nodiscard]] uint64_t totalSynchronizedUpdatesApplied()    const noexcept;
    [[nodiscard]] uint64_t totalOpportunitiesDetected()          const noexcept;
    [[nodiscard]] uint64_t totalOpportunitiesDirectionA()        const noexcept;
    [[nodiscard]] uint64_t totalOpportunitiesDirectionB()        const noexcept;
    [[nodiscard]] int64_t  maximumNetProfitBasisPoints()         const noexcept;
    [[nodiscard]] int64_t  totalNetProfitBasisPoints()           const noexcept;

    // Final latency snapshots populated during stop() after worker threads join.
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
    [[nodiscard]] LatencySnapshot strategyEvalSnapshot()    const noexcept;

    // Most recent profitable signal detected by the strategy engine.
    // Valid only after stop() returns.
    [[nodiscard]] arbitrage::strategy::TriangularOpportunity lastOpportunity() const noexcept;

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
    mutable LatencySnapshot   strategyEvalSnapshot_;

    void printSummary() const noexcept;
};

}  // namespace arbitrage::core
