#pragma once

// HotThread.hpp — the hot trading thread (Phase 2: book engine).
//
// Replaces HotThreadStub.  In addition to the Phase 1 ring-pop and latency
// measurement, the hot thread now:
//   • applies every DepthUpdate to a ThreeSymbolBook (flat-array, O(N) deltas),
//   • captures a CrossRateSnapshot after each apply (top-of-book across all symbols),
//   • records a second histogram for the book-apply duration only.
//
// Phase C will add the strategy signal check and order decision after the book
// apply; the surrounding measurement and threading infrastructure stays unchanged.
//
// Threading model:
//   start() / stop()      — owner / control thread
//   Inner loop            — hot thread (pinned core, SCHED_FIFO where permitted)

#include "book/inc/CrossRateSnapshot.hpp"
#include "exchange/inc/BinanceTypes.hpp"
#include "harness/Harness.hpp"
#include "strategy/inc/StrategyEngine.hpp"
#include "strategy/inc/TriangularOpportunity.hpp"

#include <atomic>
#include <cstdint>
#include <thread>

// Forward declaration: avoids pulling the broker header stack into every
// consumer of HotThread (tests, IoThread, etc.).
namespace arbitrage::broker { class LiveBroker; }

namespace arbitrage::core {

class HotThread
{
public:
    using HotRing = arbitrage::harness::SpscRing<
        arbitrage::exchange::DepthUpdate, 4096u>;

    explicit HotThread(HotRing& hotRing);
    ~HotThread();

    HotThread(const HotThread&)            = delete;
    HotThread& operator=(const HotThread&) = delete;

    // Pins to the given core and launches the hot thread.
    void start(int cpuCoreIndex);

    // Signals the hot thread to stop and waits for it to join.
    void stop() noexcept;

    // Attach a live broker.  When set, every profitable opportunity is queued
    // to the broker's OrderIoThread and completed attempts are drained.
    // Must be called before start().  Passing nullptr detaches the broker.
    void setBroker(arbitrage::broker::LiveBroker* broker) noexcept;

    // -----------------------------------------------------------------------
    // Telemetry — valid only after stop() returns (threads joined).
    // -----------------------------------------------------------------------

    // Latency from the I/O thread's rdtsc stamp to this thread's ring-pop.
    [[nodiscard]] const arbitrage::harness::LatencyHistogram&
        ringToBookHistogram() const noexcept;

    // Latency of the book delta-apply only (excludes ring-pop wait).
    [[nodiscard]] const arbitrage::harness::LatencyHistogram&
        bookUpdateHistogram() const noexcept;

    // Latency of the strategy evaluate() call only.
    [[nodiscard]] const arbitrage::harness::LatencyHistogram&
        strategyEvalHistogram() const noexcept;

    // Total DepthUpdates popped from the ring (synchronized + unsynchronized).
    [[nodiscard]] uint64_t totalUpdatesApplied() const noexcept;

    // Subset of totalUpdatesApplied() where isSynchronized == 1.
    [[nodiscard]] uint64_t totalSynchronizedUpdatesApplied() const noexcept;

    // Total ticks on which evaluate() returned isProfitable() == true.
    [[nodiscard]] uint64_t totalOpportunitiesDetected()  const noexcept;
    [[nodiscard]] uint64_t totalOpportunitiesDirectionA() const noexcept;
    [[nodiscard]] uint64_t totalOpportunitiesDirectionB() const noexcept;
    [[nodiscard]] int64_t  maximumNetProfitBasisPoints()  const noexcept;
    [[nodiscard]] int64_t  totalNetProfitBasisPoints()    const noexcept;

    // Most recent profitable signal; zero-initialized until the first opportunity.
    // Valid only after stop() returns.
    [[nodiscard]] arbitrage::strategy::TriangularOpportunity lastOpportunity() const noexcept;

    // Most recent CrossRateSnapshot — set after every book apply.
    // Contains zeros until the first synchronized update is applied.
    // Valid only after stop() returns.
    [[nodiscard]] arbitrage::book::CrossRateSnapshot latestSnapshot() const noexcept;

    // -----------------------------------------------------------------------
    // TLS snapshot values — public so Engine::printSummary() can read them
    // after join() without accessing freed TLS memory.
    // -----------------------------------------------------------------------
    int64_t finalRingToBookP50Ns_{ 0 };
    int64_t finalRingToBookP99Ns_{ 0 };
    int64_t finalRingToBookP999Ns_{ 0 };
    int64_t finalBookApplyP50Ns_{ 0 };
    int64_t finalBookApplyP99Ns_{ 0 };
    int64_t finalBookApplyP999Ns_{ 0 };
    int64_t finalStrategyEvalP50Ns_{ 0 };
    int64_t finalStrategyEvalP99Ns_{ 0 };
    int64_t finalStrategyEvalP999Ns_{ 0 };

private:
    HotRing& hotRing_;

    // stopRequested_: written by control thread.  Separate cache line from the
    // per-update counters (written only by the hot thread) to prevent false sharing.
    alignas(64) std::atomic<bool> stopRequested_{ false };
    std::thread                   hotThread_;

    // Order book — owned exclusively by the hot thread; never shared.
    arbitrage::book::ThreeSymbolBook book_;

    // Histograms: TLS-backed, recorded on the hot thread.
    arbitrage::harness::LatencyHistogram ringToBookHistogram_{ "hot_ring_to_book" };
    arbitrage::harness::LatencyHistogram bookUpdateHistogram_{ "hot_book_apply"   };
    arbitrage::harness::LatencyHistogram strategyEvalHistogram_{ "hot_strategy_eval" };

    // Strategy engine — stateless; held as a value member for future state.
    arbitrage::strategy::StrategyEngine strategyEngine_;

    // Optional live broker — nullptr when running in simulation-only mode.
    arbitrage::broker::LiveBroker* broker_{ nullptr };

    // Counters and latest data — written only by the hot thread;
    // read by the control thread only after join().
    alignas(64) uint64_t                             totalUpdatesApplied_{ 0u };
    uint64_t                                         totalSynchronizedUpdatesApplied_{ 0u };
    uint64_t                                         totalOpportunitiesDetected_{ 0u };
    uint64_t                                         totalOpportunitiesDirectionA_{ 0u };
    uint64_t                                         totalOpportunitiesDirectionB_{ 0u };
    int64_t                                          maximumNetProfitBasisPoints_{ 0 };
    int64_t                                          totalNetProfitBasisPoints_{ 0 };
    arbitrage::book::CrossRateSnapshot               latestSnapshot_{};
    arbitrage::strategy::TriangularOpportunity       lastOpportunity_{};

    void hotThreadLoop() noexcept;
};

}  // namespace arbitrage::core
