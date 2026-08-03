#include "broker/inc/ExecutionMetrics.hpp"

namespace arbitrage::broker {

using namespace arbitrage::harness;

// ---------------------------------------------------------------------------
// recordAttempt
// ---------------------------------------------------------------------------

void ExecutionMetrics::recordAttempt(
    uint64_t signalCaptureTimestampTicks,
    uint64_t allLegsFilledTimestampTicks,
    int64_t  predictedPnlBasisPoints,
    int64_t  realizedPnlBasisPoints,
    bool     wasCompleted) noexcept
{
    totalAttempts_.fetch_add(1u, std::memory_order_relaxed);

    if (wasCompleted)
        totalCompleted_.fetch_add(1u, std::memory_order_relaxed);
    else
        totalUnwound_.fetch_add(1u, std::memory_order_relaxed);

    // Compute signal-to-fill latency.
    if (signalCaptureTimestampTicks > 0 && allLegsFilledTimestampTicks > 0 &&
        allLegsFilledTimestampTicks > signalCaptureTimestampTicks)
    {
        const CpuTimestamp signalTs{ signalCaptureTimestampTicks };
        const CpuTimestamp fillTs{ allLegsFilledTimestampTicks };
        const int64_t latencyNs = convertToNanoseconds(signalTs, fillTs).nanoseconds;

        if (latencyNs > 0)
        {
            const uint64_t latencyU = static_cast<uint64_t>(latencyNs);
            totalFillNs_.fetch_add(latencyU, std::memory_order_relaxed);
            fillCount_.fetch_add(1u, std::memory_order_relaxed);

            // Update min.
            uint64_t currentMin = minFillNs_.load(std::memory_order_relaxed);
            while (latencyU < currentMin &&
                   !minFillNs_.compare_exchange_weak(currentMin, latencyU,
                       std::memory_order_relaxed, std::memory_order_relaxed))
            {}

            // Update max.
            uint64_t currentMax = maxFillNs_.load(std::memory_order_relaxed);
            while (latencyU > currentMax &&
                   !maxFillNs_.compare_exchange_weak(currentMax, latencyU,
                       std::memory_order_relaxed, std::memory_order_relaxed))
            {}
        }
    }

    // Compute slippage (predicted - realized).
    if (wasCompleted && predictedPnlBasisPoints != 0)
    {
        const int64_t slippage = predictedPnlBasisPoints - realizedPnlBasisPoints;
        totalSlippageBps_.fetch_add(slippage, std::memory_order_relaxed);
        slippageCount_.fetch_add(1u, std::memory_order_relaxed);
    }
}

// ---------------------------------------------------------------------------
// snapshotSummary
// ---------------------------------------------------------------------------

ExecutionSummary ExecutionMetrics::snapshotSummary() const noexcept
{
    ExecutionSummary summary;
    summary.totalAttempts  = totalAttempts_.load(std::memory_order_relaxed);
    summary.totalCompleted = totalCompleted_.load(std::memory_order_relaxed);
    summary.totalUnwound   = totalUnwound_.load(std::memory_order_relaxed);

    const uint64_t fillCount = fillCount_.load(std::memory_order_relaxed);
    if (fillCount > 0u)
    {
        const uint64_t totalNs  = totalFillNs_.load(std::memory_order_relaxed);
        summary.avgSignalToFillUs = static_cast<double>(totalNs) /
                                    (static_cast<double>(fillCount) * 1000.0);

        const uint64_t minNs = minFillNs_.load(std::memory_order_relaxed);
        const uint64_t maxNs = maxFillNs_.load(std::memory_order_relaxed);
        summary.minSignalToFillUs = minNs / 1000u;
        summary.maxSignalToFillUs = maxNs / 1000u;
    }

    const uint64_t slippageCount = slippageCount_.load(std::memory_order_relaxed);
    if (slippageCount > 0u)
    {
        summary.avgSlippageBps = totalSlippageBps_.load(std::memory_order_relaxed) /
                                 static_cast<int64_t>(slippageCount);
    }

    return summary;
}

uint64_t ExecutionMetrics::totalAttempts()  const noexcept { return totalAttempts_.load(std::memory_order_relaxed); }
uint64_t ExecutionMetrics::totalCompleted() const noexcept { return totalCompleted_.load(std::memory_order_relaxed); }
uint64_t ExecutionMetrics::totalUnwound()   const noexcept { return totalUnwound_.load(std::memory_order_relaxed); }

}  // namespace arbitrage::broker
