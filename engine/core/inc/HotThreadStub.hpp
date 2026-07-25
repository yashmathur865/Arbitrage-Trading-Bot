#pragma once

// HotThreadStub.hpp — Phase 1 placeholder for the hot trading thread.
//
// Pops DepthUpdates from the SPSC ring, measures I/O→hot delivery latency
// using the rdtsc timestamp stamped by the I/O thread, and discards the update.
//
// Phase B replaces the discard body with order-book application.
// The surrounding thread-pinning, measurement infrastructure, and counters stay.
//
// Threading model:
//   start() / stop()      — owner / control thread
//   Inner loop            — hot thread (pinned core, SCHED_FIFO where permitted)

#include "exchange/inc/BinanceTypes.hpp"
#include "harness/Harness.hpp"

#include <atomic>
#include <cstdint>
#include <thread>

namespace arbitrage::core {

class HotThreadStub
{
public:
    using HotRing = arbitrage::harness::SpscRing<
        arbitrage::exchange::DepthUpdate, 4096u>;

    explicit HotThreadStub(HotRing& hotRing);
    ~HotThreadStub();

    HotThreadStub(const HotThreadStub&)            = delete;
    HotThreadStub& operator=(const HotThreadStub&) = delete;

    // Pins to the given core and launches the hot thread.
    void start(int cpuCoreIndex);

    // Signals the hot thread to stop and waits for it to join.
    void stop() noexcept;

    // Latency from the I/O thread's rdtsc stamp to this thread's receipt.
    // Valid only after stop() returns.
    [[nodiscard]] const arbitrage::harness::LatencyHistogram&
        ioToHotLatencyHistogram() const noexcept;

    // Total DepthUpdates popped from the ring.
    // Valid only after stop() returns.
    [[nodiscard]] uint64_t totalUpdatesProcessed() const noexcept;

    // Final latency values snapshotted at end of hotThreadLoop() before TLS cleanup.
    // Public so Engine::printSummary() can read them after joining the thread.
    int64_t finalDeliveryP50Ns_{ 0 };
    int64_t finalDeliveryP99Ns_{ 0 };
    int64_t finalDeliveryP999Ns_{ 0 };

private:
    HotRing& hotRing_;

    // stopRequested_ is written by the control thread at shutdown.
    // totalUpdatesProcessed_ is written by the hot thread on every pop.
    // alignas(64) separates them onto distinct cache lines, preventing false
    // sharing between the two different-thread write patterns.
    alignas(64) std::atomic<bool> stopRequested_{ false };
    std::thread                   hotThread_;

    arbitrage::harness::LatencyHistogram ioToHotLatencyHistogram_{ "hot_io_to_hot" };
    alignas(64) uint64_t                 totalUpdatesProcessed_{ 0u };


    void hotThreadLoop() noexcept;
};

}  // namespace arbitrage::core
