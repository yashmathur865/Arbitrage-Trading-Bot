#pragma once

// FillSimulator.hpp — simulates one 3-leg triangular fill using fill-time prices.
//
// FillSimulator::simulate() is the core of the honest simulator:
//   • It receives a TriangularOpportunity (signal) and the CrossRateSnapshot
//     at fill time (signal frame + latency frames).
//   • It computes PnL using fill-time prices, NOT signal-time prices.
//   • A negative netPnlBasisPoints means the latency erased the edge.
//   • Returns Missed only when fill-time liquidity is zero on a required leg.
//
// The fill is always attempted once committed — there is no "cancel if price
// moved" logic in Phase 4.  That is the market-order semantics of a live
// triangular arb execution.
//
// Implementation in FillSimulator.cpp.

#include "book/inc/CrossRateSnapshot.hpp"
#include "simulation/inc/SimulatedFill.hpp"
#include "strategy/inc/TriangularOpportunity.hpp"

#include <cstdint>

namespace arbitrage::simulation {

// ---------------------------------------------------------------------------
class FillSimulator
{
public:
    // Simulate a 3-leg fill.
    //
    // signal           — the TriangularOpportunity that triggered the order.
    // fillSnapshot     — CrossRateSnapshot at frame (signalFrame + latency).
    // signalFrameIndex — frame at which the signal was detected.
    // fillFrameIndex   — frame at which the fill is processed.
    //
    // Returns FillStatus::Missed when fillSnapshot has zero quantity on any
    // required leg (the exchange would reject the order — no liquidity).
    // Returns FillStatus::Filled otherwise; netPnlBasisPoints may be negative.
    [[nodiscard]] static SimulatedTriangularFill simulate(
        const arbitrage::strategy::TriangularOpportunity& signal,
        const arbitrage::book::CrossRateSnapshot&         fillSnapshot,
        uint32_t                                          signalFrameIndex,
        uint32_t                                          fillFrameIndex) noexcept;
};

}  // namespace arbitrage::simulation
