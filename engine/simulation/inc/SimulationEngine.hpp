#pragma once

// SimulationEngine.hpp — offline honest-simulator composition root.
//
// Reads a recording file frame by frame, runs book → strategy → fill pipeline,
// accumulates PnL, and returns a complete SimulationResult.
//
// The pending-fill queue (kMaxPendingFills = 16 slots) holds in-flight orders:
// when a signal fires at frame K, the order is queued to fill at frame K+latency.
// As the replay advances, expired queue entries are processed against the
// current (fill-time) book state.
//
// Calling simulate() twice on the same file must produce identical results —
// that is the determinism guarantee inherited from ReplayEngine.
//
// Implementation in SimulationEngine.cpp.

#include "book/inc/BookChecksum.hpp"
#include "simulation/inc/FillSimulator.hpp"
#include "simulation/inc/LatencyModel.hpp"
#include "simulation/inc/PnLTracker.hpp"

#include <cstdint>
#include <string_view>

namespace arbitrage::simulation {

// ---------------------------------------------------------------------------
// SimulationResult — returned by SimulationEngine::simulate().
// ---------------------------------------------------------------------------
struct SimulationResult
{
    uint64_t totalFramesReplayed{ 0u };
    uint64_t totalSignalsDetected{ 0u };
    uint64_t totalFillsAttempted{ 0u };   // Filled + Missed
    uint64_t totalFillsCompleted{ 0u };   // Filled only
    uint64_t totalFillsMissed{ 0u };      // Missed (zero liquidity at fill time)

    int64_t  cumulativePnlUsdtTicks{ 0 };
    // Net PnL in basis points vs total notional deployed (0 if no fills).
    int64_t  cumulativePnlBasisPoints{ 0 };

    int64_t  maximumDrawdownUsdtTicks{ 0 };
    int64_t  bestFillNetBasisPoints{ 0 };
    int64_t  worstFillNetBasisPoints{ 0 };
    uint64_t totalNotionalDeployedUsdtTicks{ 0u };

    // Final per-symbol book checksums — used to verify determinism between runs.
    arbitrage::book::BookChecksum finalBtcUsdtChecksum{};
    arbitrage::book::BookChecksum finalEthUsdtChecksum{};
    arbitrage::book::BookChecksum finalEthBtcChecksum{};
};

// ---------------------------------------------------------------------------
// SimulationEngine
// ---------------------------------------------------------------------------
class SimulationEngine
{
public:
    explicit SimulationEngine(
        LatencyModel latencyModel = LatencyModel{}) noexcept;

    // Replay the recording at recordingFilePath through the full pipeline.
    // Returns a zeroed SimulationResult if the file cannot be opened.
    // Safe to call multiple times; internal state is fully reset each call.
    [[nodiscard]] SimulationResult simulate(
        std::string_view recordingFilePath) noexcept;

private:
    static constexpr std::size_t kMaxPendingFills = 16u;

    struct PendingFill
    {
        arbitrage::strategy::TriangularOpportunity signal{};
        uint32_t signalFrameIndex{ 0u };  // stored explicitly; never derived by subtraction
        uint32_t fillFrameIndex{ 0u };
        bool     isOccupied{ false };
    };

    LatencyModel latencyModel_;

    // Internal state — reset at the start of every simulate() call.
    PendingFill  pendingQueue_[kMaxPendingFills]{};
    uint32_t     pendingCount_{ 0u };
    PnLTracker   pnlTracker_;

    // Queue a pending fill; no-op if the queue is full.
    void enqueuePendingFill(
        const arbitrage::strategy::TriangularOpportunity& signal,
        uint32_t                                          signalFrameIndex,
        uint32_t                                          fillFrameIndex) noexcept;

    // Process all pending fills whose fillFrameIndex ≤ currentFrameIndex.
    void processExpiredFills(
        const arbitrage::book::CrossRateSnapshot& fillSnapshot,
        uint32_t                                  currentFrameIndex,
        uint64_t&                                 totalFillsAttempted) noexcept;
};

}  // namespace arbitrage::simulation
