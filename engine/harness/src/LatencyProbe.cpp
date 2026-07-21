#include "harness/inc/LatencyProbe.hpp"

namespace arbitrage::harness {

LatencyProbe::LatencyProbe(LatencyHistogram& targetHistogram) noexcept
    : targetHistogram_{ targetHistogram }
    , startTimestamp_{ readCurrentTimestamp() }
{}

LatencyProbe::~LatencyProbe() noexcept
{
    const CpuTimestamp endTimestamp = readCurrentTimestamp();
    targetHistogram_.recordSample(convertToNanoseconds(startTimestamp_, endTimestamp));
}

}  // namespace arbitrage::harness
