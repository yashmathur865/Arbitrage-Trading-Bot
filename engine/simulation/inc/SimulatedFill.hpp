#pragma once

// SimulatedFill.hpp — result types for one simulated 3-leg triangular fill.
//
// FillSimulator::simulate() returns a SimulatedTriangularFill on every
// attempted trade.  The status can be Filled (with positive OR negative PnL)
// or Missed (zero quantity on a required leg at fill time).
//
// "Instant fill at displayed price is forbidden — that is the backtest lie."
// PnL uses fill-time prices, not signal-time prices.
//
// Header-only: POD types only.  No .cpp.

#include "strategy/inc/TriangularOpportunity.hpp"

#include <cstdint>
#include <type_traits>

namespace arbitrage::simulation {

// ---------------------------------------------------------------------------
// FillStatus
// ---------------------------------------------------------------------------
enum class FillStatus : uint8_t
{
    Filled,   // order filled at fill-time prices; PnL may be positive or negative
    Missed,   // zero quantity on a required leg at fill time; order not executed
};

// ---------------------------------------------------------------------------
// SimulatedTriangularFill
//
// Memory layout (56 bytes — fits within one 64-byte L1 cache line):
//   offset  0: notionalUsdtTicks        (int64_t,  8)
//   offset  8: signalRatioPrecision     (int64_t,  8)
//   offset 16: fillRatioPrecision       (int64_t,  8)
//   offset 24: netPnlUsdtTicks          (int64_t,  8)
//   offset 32: netPnlBasisPoints        (int64_t,  8)
//   offset 40: signalFrameIndex         (uint32_t, 4)
//   offset 44: fillFrameIndex           (uint32_t, 4)
//   offset 48: status                   (uint8_t,  1)
//   offset 49: direction                (uint8_t,  1)
//   offset 50: [6 bytes trailing pad]
//   total: 56 bytes
// ---------------------------------------------------------------------------
struct SimulatedTriangularFill
{
    // How much USDT-notional was deployed.
    // = min(signal.maximumNotionalUsdtTicks, fill-time DepthAwareSizer capacity).
    int64_t notionalUsdtTicks{ 0 };

    // Gross cross-rate ratio at SIGNAL time, on the kCrossRatePrecision scale.
    // = signal.grossRatioExcess + kCrossRatePrecision.
    // Store on the fill so slippage (signalRatio - fillRatio) can be computed
    // without looking up the original TriangularOpportunity.
    int64_t signalRatioPrecision{ 0 };

    // Gross cross-rate ratio at FILL time, on the kCrossRatePrecision scale.
    // Slippage = signalRatioPrecision - fillRatioPrecision (positive = prices moved against us).
    int64_t fillRatioPrecision{ 0 };

    // Signed net PnL in USDT ticks after all three taker fees.
    // Positive = profit, negative = loss.
    int64_t netPnlUsdtTicks{ 0 };

    // Signed net PnL in basis points (netPnlUsdtTicks × 10000 / notional).
    // Negative when latency exceeded the edge at signal time.
    int64_t netPnlBasisPoints{ 0 };

    // Recording indices (frame number in the replay, not wall-clock time).
    // uint32_t supports 2^32 frames × 100ms/frame = 13.6 years of recordings.
    uint32_t signalFrameIndex{ 0u };
    uint32_t fillFrameIndex{ 0u };

    FillStatus                         status{ FillStatus::Missed };
    arbitrage::strategy::TradeDirection direction{
        arbitrage::strategy::TradeDirection::None };
};

static_assert(std::is_trivially_copyable_v<SimulatedTriangularFill>,
    "SimulatedTriangularFill must be trivially copyable");

// 56 bytes: 5 × int64_t + 2 × uint32_t + 2 × uint8_t + 6 trailing pad.
// Fits within one 64-byte L1 cache line.
static_assert(sizeof(SimulatedTriangularFill) <= 64u,
    "SimulatedTriangularFill exceeds 64-byte size budget");

}  // namespace arbitrage::simulation
