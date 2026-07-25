#include "core/inc/HotThreadStub.hpp"
#include "platform/inc/ThreadControl.hpp"

#include <chrono>

namespace arbitrage::core {

using namespace arbitrage::harness;
using namespace arbitrage::exchange;
using namespace arbitrage::platform;

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

HotThreadStub::HotThreadStub(HotRing& hotRing)
    : hotRing_{ hotRing }
{}

HotThreadStub::~HotThreadStub()
{
    stop();
}

// ---------------------------------------------------------------------------
// start / stop
// ---------------------------------------------------------------------------

void HotThreadStub::start(int cpuCoreIndex)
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

void HotThreadStub::stop() noexcept
{
    if (!hotThread_.joinable())
        return;

    stopRequested_.store(true, std::memory_order_release);
    hotThread_.join();
}

// ---------------------------------------------------------------------------
// hotThreadLoop
// ---------------------------------------------------------------------------

void HotThreadStub::hotThreadLoop() noexcept
{
    DepthUpdate update{};

    while (!stopRequested_.load(std::memory_order_relaxed))
    {
        if (hotRing_.tryPop(update))
        {
            // Measure I/O-thread-stamp → hot-thread-receipt latency.
            // receiveTimestampTicks was written by the I/O thread just after
            // readNextTextFrame() returned, before any parsing.
            const CpuTimestamp receiveTimestamp{ update.receiveTimestampTicks };
            ioToHotLatencyHistogram_.recordSample(
                convertToNanoseconds(receiveTimestamp, readCurrentTimestamp()));

            ++totalUpdatesProcessed_;
            // Phase B: replace this comment with order-book application.
        }
        else
        {
            // Ring empty: yield briefly.  The real hot thread busy-polls;
            // this stub yields so it does not consume a full core in tests.
            std::this_thread::yield();
        }
    }

    // Capture histogram snapshot BEFORE thread exits and TLS is freed.
    finalDeliveryP50Ns_  = ioToHotLatencyHistogram_.p50().nanoseconds;
    finalDeliveryP99Ns_  = ioToHotLatencyHistogram_.p99().nanoseconds;
    finalDeliveryP999Ns_ = ioToHotLatencyHistogram_.p999().nanoseconds;
}

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------

const LatencyHistogram& HotThreadStub::ioToHotLatencyHistogram() const noexcept
{
    return ioToHotLatencyHistogram_;
}

uint64_t HotThreadStub::totalUpdatesProcessed() const noexcept
{
    return totalUpdatesProcessed_;
}

}  // namespace arbitrage::core
