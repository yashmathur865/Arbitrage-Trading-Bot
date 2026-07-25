#pragma once

// Engine.hpp — top-level composition root for the Phase 1 ingest engine.
//
// Wiring:
//   initializeHarness()  ← global logger + recorder (Phase 0 facade)
//   HotRing              ← SpscRing<DepthUpdate, 4096> (bridge between threads)
//   HotThreadStub        ← pinned consumer (core hotThreadCoreIndex)
//   IoThread             ← pinned producer (core ioThreadCoreIndex)
//
// start() blocks until SIGINT / SIGTERM / stop() is called.
// stop() drains both threads in the correct order and shuts down the harness.

#include "core/inc/HotThreadStub.hpp"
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

private:
    EngineConfig config_;

    // Heap-allocated: contains large embedded ring buffers.
    std::unique_ptr<IoThread::HotRing> hotRing_;
    std::unique_ptr<HotThreadStub>     hotThread_;
    std::unique_ptr<IoThread>          ioThread_;

    std::atomic<bool> stopRequested_{ false };
    bool              started_{ false };

    void printSummary() const noexcept;
};

}  // namespace arbitrage::core
