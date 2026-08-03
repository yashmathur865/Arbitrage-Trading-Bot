#pragma once

// LatencyModel.hpp — models how many recorded book frames to advance between
// a signal detection and a simulated fill.
//
// One Binance @100ms frame ≈ 100 ms of real time.  A one-way internet latency
// of 100 ms to AWS Tokyo therefore corresponds to 1 frame.  Colocation would
// reduce this to 0 frames (sub-millisecond round-trip).
//
// The frame-based model avoids TSC-frequency conversion: the simulation only
// uses frame indices, never wall-clock timestamps.
//
// Header-only: trivial arithmetic only.  No .cpp.

#include <cstdint>

namespace arbitrage::simulation {

// ---------------------------------------------------------------------------
class LatencyModel
{
public:
    // Default: 1 frame ≈ 100 ms one-way internet latency to Binance AWS Tokyo.
    // Conservative for a dev machine on the public internet.
    // Colocation target: 0 frames (fill at the same frame as the signal).
    static constexpr uint32_t kDefaultOneWayLatencyFrames = 1u;

    explicit LatencyModel(
        uint32_t oneWayLatencyFrames = kDefaultOneWayLatencyFrames) noexcept
        : oneWayLatencyFrames_{ oneWayLatencyFrames }
    {}

    // Number of frames between signal detection and fill.
    [[nodiscard]] uint32_t oneWayLatencyFrames() const noexcept
    {
        return oneWayLatencyFrames_;
    }

    // Frame index at which an order sent at signalFrameIndex is filled.
    [[nodiscard]] uint32_t fillFrameIndex(uint32_t signalFrameIndex) const noexcept
    {
        return signalFrameIndex + oneWayLatencyFrames_;
    }

private:
    uint32_t oneWayLatencyFrames_;
};

}  // namespace arbitrage::simulation
