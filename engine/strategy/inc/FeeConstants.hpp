#pragma once

// FeeConstants.hpp — compile-time fee model for Binance triangular arbitrage.
//
// Binance taker fee: 0.1% per executed leg = 10 basis points.
// A triangular trade requires three legs, so the minimum gross profit
// required to break even after fees is 30 basis points.
//
// kCrossRatePrecision is the integer scale factor used throughout the
// strategy layer.  A computed ratio of kCrossRatePrecision represents exactly
// 1.0 (parity: no profit, no loss).  A ratio of kMinimumProfitableRatio
// represents 1.003 — the exact break-even point after three taker legs.
//
// All arithmetic in CrossRateCalculator produces values on this scale so that
// profit comparisons reduce to a single integer comparison with no division.
//
// Header-only: all values are compile-time constants.  No .cpp.

#include <cstdint>

namespace arbitrage::strategy {

// ---------------------------------------------------------------------------
// Fee model
// ---------------------------------------------------------------------------

// Binance spot taker fee: 0.1% = 10 basis points per leg.
inline constexpr int64_t kTakerFeePerLegBasisPoints = 10LL;

// Total fee cost for a three-leg triangular round-trip: 30 basis points.
inline constexpr int64_t kThreeLegFeeBasisPoints = 30LL;

// ---------------------------------------------------------------------------
// Fixed-point precision scale
// ---------------------------------------------------------------------------

// kCrossRatePrecision: the integer that represents the ratio 1.0 (parity).
// Chosen as 10^9 so that:
//   • The minimum meaningful increment (1 basis point = 0.0001) maps to
//     kCrossRatePrecision / 10000 = 100'000 — well above integer rounding.
//   • Intermediate __int128 products remain safely below 2^127.
//   • Profit in basis points = (ratio - kCrossRatePrecision) * 10000
//                              / kCrossRatePrecision  (rounded down).
inline constexpr int64_t kCrossRatePrecision = 1'000'000'000LL;  // 10^9

// Minimum ratio required for a trade to be profitable after all three fees.
// Equals kCrossRatePrecision × (1 + 30 / 10000) = kCrossRatePrecision × 1.003
// = 1'003'000'000.
inline constexpr int64_t kMinimumProfitableRatio =
    kCrossRatePrecision +
    (kCrossRatePrecision * kThreeLegFeeBasisPoints / 10'000LL);

// Self-validating: the minimum profitable ratio must be strictly above parity.
static_assert(kMinimumProfitableRatio > kCrossRatePrecision,
    "kMinimumProfitableRatio must be above kCrossRatePrecision (parity)");

// Sanity-check the exact value (1% above parity → 10x the 30 bp threshold).
static_assert(kMinimumProfitableRatio == 1'003'000'000LL,
    "kMinimumProfitableRatio must equal exactly 1'003'000'000");

// Overflow guard: if kCrossRatePrecision were ever increased, the basis-point
// conversion  (ratio × 10,000) could silently overflow int64_t.
// 900'000'000'000'000 × 10,000 = 9 × 10¹⁸ < 9.22 × 10¹⁸ (int64_t max). Safe.
static_assert(kCrossRatePrecision <= 900'000'000'000'000LL,
    "kCrossRatePrecision is too large: ratio × 10,000 would overflow int64_t");

// Pre-computed fee threshold excess — avoids a multiply/divide on every hot-path tick.
//   = kCrossRatePrecision × kThreeLegFeeBasisPoints / 10000
//   = 10^9 × 30 / 10000
//   = 3,000,000
// Used in StrategyEngine::evaluate() and Phase 4 FillSimulator::simulate().
inline constexpr int64_t kFeeThresholdExcess =
    kCrossRatePrecision * kThreeLegFeeBasisPoints / 10'000LL;

static_assert(kFeeThresholdExcess == 3'000'000LL,
    "kFeeThresholdExcess must equal exactly 3,000,000");

}  // namespace arbitrage::strategy
