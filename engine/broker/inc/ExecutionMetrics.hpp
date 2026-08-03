#pragma once

// ExecutionMetrics.hpp — rdtsc signal-to-fill latency + slippage measurement.
//
// Tracks the execution quality of live trades:
//   • Signal-to-fill latency: rdtsc timestamp delta from strategy signal
//     detection to all 3 legs filling.
//   • Slippage: difference between predicted PnL (from TriangularOpportunity)
//     and realized PnL (from AttemptSummary), in basis points.
//
// Written by OrderIoThread (fills timestamps in AttemptSummary).
// Read by LiveBroker::processCompletedAttempts() and TelemetryWriter.
//
// Thread safety: all counters use std::atomic with relaxed ordering.
// TelemetryWriter reads slightly stale values — acceptable for monitoring.
//
// Implementation in ExecutionMetrics.cpp.

#include "harness/inc/CpuClock.hpp"

#include <atomic>
#include <cstdint>
#include <limits>

namespace arbitrage::broker {

// ---------------------------------------------------------------------------
// ExecutionSummary — snapshot for TelemetryWriter JSON output.
// ---------------------------------------------------------------------------
struct ExecutionSummary
{
    uint64_t totalAttempts{ 0u };
    uint64_t totalCompleted{ 0u };
    uint64_t totalUnwound{ 0u };
    double   avgSignalToFillUs{ 0.0 };    // average signal→all-legs-filled (µs)
    int64_t  avgSlippageBps{ 0 };         // average (predicted - realized) PnL (bps)
    uint64_t minSignalToFillUs{ 0u };
    uint64_t maxSignalToFillUs{ 0u };
};

// ---------------------------------------------------------------------------
class ExecutionMetrics
{
public:
    ExecutionMetrics() noexcept = default;

    // Called by LiveBroker after each completed attempt.
    // signalCaptureTimestampTicks: from TradingSignal::opportunity.captureTimestampTicks
    // allLegsFilledTimestampTicks: rdtsc when the final submitMarketOrder returned
    // predictedPnlBps: TradingSignal::opportunity.netProfitBasisPoints
    // realizedPnlBps:  AttemptSummary::realizedPnlUsdtTicks converted to bps (approximate)
    void recordAttempt(uint64_t signalCaptureTimestampTicks,
                       uint64_t allLegsFilledTimestampTicks,
                       int64_t  predictedPnlBasisPoints,
                       int64_t  realizedPnlBasisPoints,
                       bool     wasCompleted) noexcept;

    // Thread-safe snapshot for TelemetryWriter.
    [[nodiscard]] ExecutionSummary snapshotSummary() const noexcept;

    // Individual accessors.
    [[nodiscard]] uint64_t totalAttempts()  const noexcept;
    [[nodiscard]] uint64_t totalCompleted() const noexcept;
    [[nodiscard]] uint64_t totalUnwound()   const noexcept;

private:
    std::atomic<uint64_t> totalAttempts_{ 0u };
    std::atomic<uint64_t> totalCompleted_{ 0u };
    std::atomic<uint64_t> totalUnwound_{ 0u };

    // Signal-to-fill latency stats (in nanoseconds).
    std::atomic<uint64_t> totalFillNs_{ 0u };      // sum of all latencies
    std::atomic<uint64_t> fillCount_{ 0u };         // samples counted
    std::atomic<uint64_t> minFillNs_{ std::numeric_limits<uint64_t>::max() };
    std::atomic<uint64_t> maxFillNs_{ 0u };

    // Slippage stats (bps, signed).
    std::atomic<int64_t>  totalSlippageBps_{ 0 };  // sum
    std::atomic<uint64_t> slippageCount_{ 0u };
};

}  // namespace arbitrage::broker
