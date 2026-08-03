#pragma once

// TriangularOpportunity.hpp — result of one strategy signal evaluation.
//
// StrategyEngine::evaluate(const CrossRateSnapshot&) returns one of these
// on every hot-thread tick.  When isProfitable() is false, no trade should
// be attempted.  When isProfitable() is true, the direction, net profit in
// basis points, and maximum tradeable notional are all populated.
//
// Design constraints:
//   • Trivially copyable — can live in an SPSC ring or be copied by value
//     cheaply on the hot thread.
//   • No heap allocation.
//   • All monetary values in fixed-point integer ticks.  No float.
//   • Default-constructed value is always "no opportunity" (isProfitable()
//     returns false).
//
// Header-only: struct + enum only.  No .cpp.

#include "strategy/inc/FeeConstants.hpp"

#include <cstdint>
#include <type_traits>

namespace arbitrage::strategy {

// ---------------------------------------------------------------------------
// TradeDirection — which leg order executes the triangle.
// ---------------------------------------------------------------------------
enum class TradeDirection : uint8_t
{
    None = 0,  // no profitable opportunity; do not trade

    // Direction A: USDT → ETH → BTC → USDT
    //   Leg 1: buy  ETH  with USDT at ETHUSDT ask
    //   Leg 2: sell ETH  for  BTC  at ETHBTC  bid
    //   Leg 3: sell BTC  for  USDT at BTCUSDT bid
    // Profitable when (ethBtcBid × btcUsdtBid) / ethUsdtAsk > 1.003
    AToB = 1,

    // Direction B: BTC → ETH → USDT → BTC
    //   Leg 1: buy  ETH  with BTC  at ETHBTC  ask
    //   Leg 2: sell ETH  for  USDT at ETHUSDT bid
    //   Leg 3: buy  BTC  with USDT at BTCUSDT ask (implied: sell USDT for BTC)
    // Profitable when (ethUsdtBid / btcUsdtAsk) / ethBtcAsk > 1.003
    BToA = 2,
};

// ---------------------------------------------------------------------------
// TriangularOpportunity — output of StrategyEngine::evaluate().
// ---------------------------------------------------------------------------
struct TriangularOpportunity
{
    TradeDirection direction{ TradeDirection::None };

    // Gross ratio above kCrossRatePrecision (parity).
    // Units: same scale as kCrossRatePrecision (10^9 = 100.00%).
    // Value: (computed_ratio - kCrossRatePrecision).
    // Zero when direction == None.
    int64_t grossRatioExcess{ 0 };

    // Net profit in basis points after subtracting all three taker fees.
    // Computed as: (grossRatioExcess - feeThresholdExcess) × 10000
    //              / kCrossRatePrecision   (rounded down, never negative here).
    // Zero when direction == None.
    int64_t netProfitBasisPoints{ 0 };

    // Maximum tradeable notional in USDT ticks, depth-constrained to what the
    // worst-leg best price level can absorb.  Capped at kMaximumNotionalUsdtTicks.
    // Zero when direction == None or when any required leg has zero quantity.
    int64_t maximumNotionalUsdtTicks{ 0 };

    // rdtsc timestamp from the CrossRateSnapshot that triggered this signal.
    // Used to measure strategy-eval-to-order latency in Phase 4.
    // Zero when direction == None.
    uint64_t captureTimestampTicks{ 0u };

    // Returns true when this struct represents a real, actionable opportunity.
    // The only authoritative test — do not compare direction != None directly.
    // constexpr: allows compile-time strategy signal construction in static_asserts
    // and constexpr test fixtures.
    [[nodiscard]] constexpr bool isProfitable() const noexcept
    {
        return direction != TradeDirection::None && netProfitBasisPoints > 0;
    }
};

// TriangularOpportunity must be trivially copyable so it can be placed in
// an SPSC ring (Phase 4) or returned by value from the hot-path evaluate().
static_assert(std::is_trivially_copyable_v<TriangularOpportunity>,
    "TriangularOpportunity must be trivially copyable");

// Must fit within 48 bytes (one cache line minus 16 bytes of ring metadata).
static_assert(sizeof(TriangularOpportunity) <= 48u,
    "TriangularOpportunity exceeds 48-byte size budget");

}  // namespace arbitrage::strategy
