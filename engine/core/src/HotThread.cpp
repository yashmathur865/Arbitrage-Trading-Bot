#include "core/inc/HotThread.hpp"
#include "broker/inc/LiveBroker.hpp"
#include "platform/inc/ThreadControl.hpp"

namespace arbitrage::core {

using namespace arbitrage::book;
using namespace arbitrage::exchange;
using namespace arbitrage::harness;
using namespace arbitrage::platform;

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

HotThread::HotThread(HotRing& hotRing)
    : hotRing_{ hotRing }
{}

HotThread::~HotThread()
{
    stop();
}

// ---------------------------------------------------------------------------
// start / stop
// ---------------------------------------------------------------------------

void HotThread::start(int cpuCoreIndex)
{
    stopRequested_.store(false, std::memory_order_relaxed);

    hotThread_ = std::thread([this, cpuCoreIndex]() noexcept
    {
        const ThreadControlResult pinResult = pinCurrentThreadToCore(cpuCoreIndex);
        if (!pinResult.succeeded)
        {
            // Pinning failure is not fatal — latency numbers will have more
            // jitter, but correctness is unaffected.
        }
        static_cast<void>(setCurrentThreadToRealtimePriority(1));
        static_cast<void>(setCurrentThreadName("arbitrage/hot"));

        hotThreadLoop();
    });
}

void HotThread::stop() noexcept
{
    if (!hotThread_.joinable())
        return;

    stopRequested_.store(true, std::memory_order_release);
    hotThread_.join();
}

void HotThread::setBroker(arbitrage::broker::LiveBroker* broker) noexcept
{
    broker_ = broker;
}

// ---------------------------------------------------------------------------
// hotThreadLoop
// ---------------------------------------------------------------------------

void HotThread::hotThreadLoop() noexcept
{
    DepthUpdate update{};

    while (!stopRequested_.load(std::memory_order_relaxed))
    {
        if (hotRing_.tryPop(update))
        {
            // ---------------------------------------------------------------
            // 1. Stamp ring-pop receipt time and record ring → hot latency.
            //    receiveTimestampTicks was written by the I/O thread at frame
            //    receipt, before any parsing.
            // ---------------------------------------------------------------
            const CpuTimestamp receiveTimestamp{ update.receiveTimestampTicks };
            const CpuTimestamp hotReceiptTimestamp = readCurrentTimestamp();
            ringToBookHistogram_.recordSample(
                convertToNanoseconds(receiveTimestamp, hotReceiptTimestamp));

            // ---------------------------------------------------------------
            // 2. Apply the depth delta to the book.
            //    If isSynchronized == 0 the book ignores the update internally.
            // ---------------------------------------------------------------
            book_.applyDepthUpdate(update);

            const CpuTimestamp bookApplyEnd = readCurrentTimestamp();
            bookUpdateHistogram_.recordSample(
                convertToNanoseconds(hotReceiptTimestamp, bookApplyEnd));

            // ---------------------------------------------------------------
            // 3. Capture top-of-book snapshot and run the strategy signal check.
            // ---------------------------------------------------------------
            latestSnapshot_ = captureFromBook(book_);

            const CpuTimestamp strategyEvalStart = readCurrentTimestamp();
            const arbitrage::strategy::TriangularOpportunity opportunity =
                strategyEngine_.evaluate(latestSnapshot_);
            const CpuTimestamp strategyEvalEnd = readCurrentTimestamp();
            strategyEvalHistogram_.recordSample(
                convertToNanoseconds(strategyEvalStart, strategyEvalEnd));

            if (opportunity.isProfitable())
            {
                ++totalOpportunitiesDetected_;
                if (opportunity.direction == arbitrage::strategy::TradeDirection::AToB)
                    ++totalOpportunitiesDirectionA_;
                else
                    ++totalOpportunitiesDirectionB_;

                if (opportunity.netProfitBasisPoints > maximumNetProfitBasisPoints_)
                    maximumNetProfitBasisPoints_ = opportunity.netProfitBasisPoints;
                totalNetProfitBasisPoints_ += opportunity.netProfitBasisPoints;
                lastOpportunity_ = opportunity;

                // Attempt the trade on the live broker (non-blocking SPSC push).
                if (broker_ != nullptr)
                    static_cast<void>(broker_->attemptTrade(opportunity, latestSnapshot_));
            }

            // Drain any completed attempt summaries from the broker result ring.
            // Called every update (O(1) when empty) so results are processed promptly.
            if (broker_ != nullptr)
                broker_->processCompletedAttempts();

            // ---------------------------------------------------------------
            // 4. Bookkeeping.
            // ---------------------------------------------------------------
            ++totalUpdatesApplied_;
            if (update.isSynchronized != 0u)
            {
                ++totalSynchronizedUpdatesApplied_;
            }
        }
        else
        {
            // Ring empty.  _mm_pause() signals a spin-wait to the CPU:
            // it avoids the 1–15 µs context-switch tail spike that
            // std::this_thread::yield() can introduce, while still
            // allowing the pipeline to handle memory-order speculation.
            // Phase C replaces this entire else-branch with pure busy-poll
            // once the strategy call runs inline after the book apply.
#if defined(__x86_64__) || defined(_M_X64)
            _mm_pause();
#else
            std::this_thread::yield();
#endif
        }
    }

    // -----------------------------------------------------------------------
    // Capture histogram snapshots BEFORE the thread exits and TLS is freed.
    // Engine::printSummary() reads these public members after join().
    // -----------------------------------------------------------------------
    finalRingToBookP50Ns_   = ringToBookHistogram_.p50().nanoseconds;
    finalRingToBookP99Ns_   = ringToBookHistogram_.p99().nanoseconds;
    finalRingToBookP999Ns_  = ringToBookHistogram_.p999().nanoseconds;
    finalBookApplyP50Ns_    = bookUpdateHistogram_.p50().nanoseconds;
    finalBookApplyP99Ns_    = bookUpdateHistogram_.p99().nanoseconds;
    finalBookApplyP999Ns_   = bookUpdateHistogram_.p999().nanoseconds;
    finalStrategyEvalP50Ns_ = strategyEvalHistogram_.p50().nanoseconds;
    finalStrategyEvalP99Ns_ = strategyEvalHistogram_.p99().nanoseconds;
    finalStrategyEvalP999Ns_= strategyEvalHistogram_.p999().nanoseconds;
}

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------

const LatencyHistogram& HotThread::ringToBookHistogram() const noexcept
{
    return ringToBookHistogram_;
}

const LatencyHistogram& HotThread::bookUpdateHistogram() const noexcept
{
    return bookUpdateHistogram_;
}

uint64_t HotThread::totalUpdatesApplied() const noexcept
{
    return totalUpdatesApplied_;
}

uint64_t HotThread::totalSynchronizedUpdatesApplied() const noexcept
{
    return totalSynchronizedUpdatesApplied_;
}

uint64_t HotThread::totalOpportunitiesDetected()  const noexcept { return totalOpportunitiesDetected_;  }
uint64_t HotThread::totalOpportunitiesDirectionA() const noexcept { return totalOpportunitiesDirectionA_; }
uint64_t HotThread::totalOpportunitiesDirectionB() const noexcept { return totalOpportunitiesDirectionB_; }
int64_t  HotThread::maximumNetProfitBasisPoints()  const noexcept { return maximumNetProfitBasisPoints_;  }
int64_t  HotThread::totalNetProfitBasisPoints()    const noexcept { return totalNetProfitBasisPoints_;    }

const LatencyHistogram& HotThread::strategyEvalHistogram() const noexcept
{
    return strategyEvalHistogram_;
}

arbitrage::strategy::TriangularOpportunity HotThread::lastOpportunity() const noexcept
{
    return lastOpportunity_;
}

CrossRateSnapshot HotThread::latestSnapshot() const noexcept
{
    // Safe only after stop() returns (hot thread joined).
    return latestSnapshot_;
}

}  // namespace arbitrage::core
