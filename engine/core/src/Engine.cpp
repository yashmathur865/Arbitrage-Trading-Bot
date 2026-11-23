#include "core/inc/Engine.hpp"
#include "harness/Harness.hpp"
#include "platform/inc/ThreadControl.hpp"

#include <chrono>
#include <cstdio>
#include <csignal>
#include <thread>

namespace arbitrage::core {

using namespace arbitrage::harness;
using namespace arbitrage::platform;

// ---------------------------------------------------------------------------
// Signal handling — one global flag set by SIGINT / SIGTERM.
// Only an atomic store is performed in the handler; all clean-up happens in
// the main thread after the blocking loop detects the flag.
// ---------------------------------------------------------------------------

static std::atomic<bool> sStopSignalReceived{ false };

static void handleStopSignal(int signalNumber) noexcept
{
    static_cast<void>(signalNumber);
    sStopSignalReceived.store(true, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

Engine::Engine(const EngineConfig& config)
    : config_{ config }
{}

Engine::~Engine()
{
    stop();
}

// ---------------------------------------------------------------------------
// start
// ---------------------------------------------------------------------------

void Engine::start()
{
    // Reset the global stop flag in case this Engine instance follows a
    // previous one in the same process (e.g., sequential test runs).
    sStopSignalReceived.store(false, std::memory_order_relaxed);

    // -----------------------------------------------------------------------
    // 1. Initialise the Phase 0 harness (logger + recorder + clock).
    // -----------------------------------------------------------------------
    initializeHarness(config_.logOutputPath, config_.recordingOutputDirectory);

    AsyncLogger&        logger   = getGlobalLogger();
    MarketDataRecorder& recorder = getGlobalRecorder();

    // -----------------------------------------------------------------------
    // 2. Pin the main (owner) thread to core 0 for administrative work.
    // -----------------------------------------------------------------------
    static_cast<void>(pinCurrentThreadToCore(0));
    static_cast<void>(setCurrentThreadName("arbitrage/main"));

    logger.logInfo("Engine: starting");

    // -----------------------------------------------------------------------
    // 3. Create the SPSC ring that bridges I/O thread → hot thread.
    //    Heap-allocated: SpscRing<DepthUpdate, 4096> ≈ 2.7 MB.
    // -----------------------------------------------------------------------
    hotRing_ = std::make_unique<IoThread::HotRing>();

    // -----------------------------------------------------------------------
    // 4. Start the hot thread on its dedicated core.
    // -----------------------------------------------------------------------
    hotThread_ = std::make_unique<HotThread>(*hotRing_);
    if (config_.liveBroker_ != nullptr)
        hotThread_->setBroker(config_.liveBroker_);
    hotThread_->start(config_.hotThreadCoreIndex);
    logger.logInfo("Engine: hot thread started");

    // -----------------------------------------------------------------------
    // 5. Start the I/O thread on its dedicated core.
    // -----------------------------------------------------------------------
    ioThread_ = std::make_unique<IoThread>(*hotRing_, recorder, logger);
    ioThread_->setRulesGuard(config_.rulesGuard_);
    ioThread_->start(config_.ioThreadCoreIndex);
    logger.logInfo("Engine: I/O thread started");

    started_ = true;

    // -----------------------------------------------------------------------
    // 6. Install signal handlers and block until stop is requested.
    // -----------------------------------------------------------------------
    std::signal(SIGINT,  handleStopSignal);
    std::signal(SIGTERM, handleStopSignal);

    logger.logInfo("Engine: running — send SIGINT or SIGTERM to stop");

    while (!sStopSignalReceived.load(std::memory_order_relaxed) &&
           !stopRequested_.load(std::memory_order_relaxed))
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    stop();
}

// ---------------------------------------------------------------------------
// setBroker
// ---------------------------------------------------------------------------

void Engine::setBroker(arbitrage::broker::LiveBroker* broker) noexcept
{
    config_.liveBroker_ = broker;
    // If hotThread_ already exists (called after start()), wire immediately.
    if (hotThread_)
        hotThread_->setBroker(broker);
}

void Engine::setRulesGuard(arbitrage::exchange::ExchangeRulesGuard* guard) noexcept
{
    config_.rulesGuard_ = guard;
}

// ---------------------------------------------------------------------------
// stop
// ---------------------------------------------------------------------------

void Engine::stop() noexcept
{
    if (stopRequested_.exchange(true, std::memory_order_acq_rel))
        return;  // already stopping

    if (!started_)
        return;

    // Stop I/O first — no more updates produced after this returns.
    if (ioThread_)
        ioThread_->stop();

    // Stop hot thread — ring is now drained.
    if (hotThread_)
        hotThread_->stop();

    printSummary();

    shutdownHarness();
}

// ---------------------------------------------------------------------------
// printSummary
// ---------------------------------------------------------------------------

void Engine::printSummary() const noexcept
{
    std::puts("\n===== Engine Summary =====");

    if (ioThread_)
    {
        std::printf("  Frames received:  %llu\n",
                    static_cast<unsigned long long>(ioThread_->totalFramesReceived()));
        std::printf("  Gaps detected:    %llu\n",
                    static_cast<unsigned long long>(ioThread_->totalGapsDetected()));
        std::printf("  Reconnects:       %llu\n",
                    static_cast<unsigned long long>(ioThread_->totalReconnects()));
        std::printf("  Ring drops:       %llu\n",
                    static_cast<unsigned long long>(ioThread_->totalDroppedFrames()));

        receiveToRingSnapshot_.p50Nanoseconds  = ioThread_->finalReceiveP50Ns_;
        receiveToRingSnapshot_.p99Nanoseconds  = ioThread_->finalReceiveP99Ns_;
        receiveToRingSnapshot_.p999Nanoseconds = ioThread_->finalReceiveP999Ns_;
        parseSnapshot_.p50Nanoseconds          = ioThread_->finalParseP50Ns_;
        parseSnapshot_.p99Nanoseconds          = ioThread_->finalParseP99Ns_;
        parseSnapshot_.p999Nanoseconds         = ioThread_->finalParseP999Ns_;
    }

    if (hotThread_)
    {
        std::printf("  Updates consumed:           %llu\n",
                    static_cast<unsigned long long>(hotThread_->totalUpdatesApplied()));
        std::printf("  Synchronized updates:       %llu\n",
                    static_cast<unsigned long long>(hotThread_->totalSynchronizedUpdatesApplied()));

        ioToHotSnapshot_.p50Nanoseconds  = hotThread_->finalRingToBookP50Ns_;
        ioToHotSnapshot_.p99Nanoseconds  = hotThread_->finalRingToBookP99Ns_;
        ioToHotSnapshot_.p999Nanoseconds = hotThread_->finalRingToBookP999Ns_;

        ringToBookSnapshot_.p50Nanoseconds  = hotThread_->finalRingToBookP50Ns_;
        ringToBookSnapshot_.p99Nanoseconds  = hotThread_->finalRingToBookP99Ns_;
        ringToBookSnapshot_.p999Nanoseconds = hotThread_->finalRingToBookP999Ns_;

        bookApplySnapshot_.p50Nanoseconds  = hotThread_->finalBookApplyP50Ns_;
        bookApplySnapshot_.p99Nanoseconds  = hotThread_->finalBookApplyP99Ns_;
        bookApplySnapshot_.p999Nanoseconds = hotThread_->finalBookApplyP999Ns_;

        strategyEvalSnapshot_.p50Nanoseconds  = hotThread_->finalStrategyEvalP50Ns_;
        strategyEvalSnapshot_.p99Nanoseconds  = hotThread_->finalStrategyEvalP99Ns_;
        strategyEvalSnapshot_.p999Nanoseconds = hotThread_->finalStrategyEvalP999Ns_;

        std::printf("  Ring \u2192 book latency:\n");
        std::printf("    p50:   %6lld ns\n",  static_cast<long long>(ringToBookSnapshot_.p50Nanoseconds));
        std::printf("    p99:   %6lld ns\n",  static_cast<long long>(ringToBookSnapshot_.p99Nanoseconds));
        std::printf("    p99.9: %6lld ns\n",  static_cast<long long>(ringToBookSnapshot_.p999Nanoseconds));
        std::printf("  Book apply latency:\n");
        std::printf("    p50:   %6lld ns\n",  static_cast<long long>(bookApplySnapshot_.p50Nanoseconds));
        std::printf("    p99:   %6lld ns\n",  static_cast<long long>(bookApplySnapshot_.p99Nanoseconds));
        std::printf("    p99.9: %6lld ns\n",  static_cast<long long>(bookApplySnapshot_.p999Nanoseconds));
        std::printf("  Strategy eval latency:\n");
        std::printf("    p50:   %6lld ns\n",  static_cast<long long>(strategyEvalSnapshot_.p50Nanoseconds));
        std::printf("    p99:   %6lld ns\n",  static_cast<long long>(strategyEvalSnapshot_.p99Nanoseconds));
        std::printf("    p99.9: %6lld ns\n",  static_cast<long long>(strategyEvalSnapshot_.p999Nanoseconds));
        std::printf("  Opportunities detected:     %llu\n",
                    static_cast<unsigned long long>(hotThread_->totalOpportunitiesDetected()));
    }

    std::puts("==========================");
}

// ---------------------------------------------------------------------------
// Metrics accessors — valid only after stop() (threads joined)
// ---------------------------------------------------------------------------

uint64_t Engine::totalFramesReceived()            const noexcept { return ioThread_  ? ioThread_->totalFramesReceived()                  : 0u; }
uint64_t Engine::totalGapsDetected()              const noexcept { return ioThread_  ? ioThread_->totalGapsDetected()                    : 0u; }
uint64_t Engine::totalReconnects()                const noexcept { return ioThread_  ? ioThread_->totalReconnects()                      : 0u; }
uint64_t Engine::totalDroppedFrames()             const noexcept { return ioThread_  ? ioThread_->totalDroppedFrames()                   : 0u; }
uint64_t Engine::totalUpdatesConsumed()           const noexcept { return hotThread_ ? hotThread_->totalUpdatesApplied()                 : 0u; }
uint64_t Engine::totalSynchronizedUpdatesApplied()const noexcept { return hotThread_ ? hotThread_->totalSynchronizedUpdatesApplied()     : 0u; }
uint64_t Engine::totalOpportunitiesDetected()      const noexcept { return hotThread_ ? hotThread_->totalOpportunitiesDetected()           : 0u; }
uint64_t Engine::totalOpportunitiesDirectionA()    const noexcept { return hotThread_ ? hotThread_->totalOpportunitiesDirectionA()         : 0u; }
uint64_t Engine::totalOpportunitiesDirectionB()    const noexcept { return hotThread_ ? hotThread_->totalOpportunitiesDirectionB()         : 0u; }
int64_t  Engine::maximumNetProfitBasisPoints()     const noexcept { return hotThread_ ? hotThread_->maximumNetProfitBasisPoints()          : 0;  }
int64_t  Engine::totalNetProfitBasisPoints()       const noexcept { return hotThread_ ? hotThread_->totalNetProfitBasisPoints()            : 0;  }

Engine::LatencySnapshot Engine::receiveToRingSnapshot() const noexcept { return receiveToRingSnapshot_; }
Engine::LatencySnapshot Engine::parseSnapshot()          const noexcept { return parseSnapshot_;         }
Engine::LatencySnapshot Engine::ioToHotSnapshot()        const noexcept { return ioToHotSnapshot_;       }
Engine::LatencySnapshot Engine::ringToBookSnapshot()     const noexcept { return ringToBookSnapshot_;    }
Engine::LatencySnapshot Engine::bookApplySnapshot()      const noexcept { return bookApplySnapshot_;     }
Engine::LatencySnapshot Engine::strategyEvalSnapshot()   const noexcept { return strategyEvalSnapshot_;  }

arbitrage::strategy::TriangularOpportunity Engine::lastOpportunity() const noexcept
{
    return hotThread_ ? hotThread_->lastOpportunity() : arbitrage::strategy::TriangularOpportunity{};
}

arbitrage::book::CrossRateSnapshot Engine::latestCrossRateSnapshot() const noexcept
{
    return hotThread_ ? hotThread_->latestSnapshot() : arbitrage::book::CrossRateSnapshot{};
}

}  // namespace arbitrage::core
