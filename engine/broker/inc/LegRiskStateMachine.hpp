#pragma once

// LegRiskStateMachine.hpp — per-attempt three-leg execution state machine.
//
// Manages one complete triangular arbitrage attempt:
//   Idle → Leg1Pending → Leg2Pending → Leg3Pending → Complete
// with unwind paths:
//   Leg2Pending (fail) → Unwinding (sell ETH back) → UnwindComplete
//   Leg3Pending (fail) → Unwinding (close net BTC/USDT position) → UnwindComplete
//   Unwinding   (fail) → Aborted (manual intervention required)
//
// The caller (OrderIoThread) drives the machine synchronously:
//   1. attempt(opportunity, snapshot)        — start a new attempt
//   2. currentOrderRequest()                 — get the order to submit next
//   3. <submit via BinanceOrderRestClient>
//   4. onOrderResult(result)                 — advance the machine
//   5. Repeat 2–4 while needsOrderSubmission()
//
// Leg quantity derivation:
//   Leg 1: computed from opportunity.maximumNotionalUsdtTicks and snapshot prices.
//   Leg 2: set to leg 1 executedQuantityLots (exact fill, not estimate).
//   Leg 3: derived from leg 2 cumulativeQuoteQuantityTicks (exact fill amount).
//   Unwind: mirrors the leg that opened the residual position.
//
// Key invariant: netEthInventoryLots() and netBtcInventoryLots() are zero in
// Idle, Complete, and UnwindComplete states.  Non-zero only in Aborted.
//
// Implementation in LegRiskStateMachine.cpp.

#include "book/inc/CrossRateSnapshot.hpp"
#include "broker/inc/OrderTypes.hpp"
#include "strategy/inc/TriangularOpportunity.hpp"

#include <cstdint>

namespace arbitrage::broker {

// ---------------------------------------------------------------------------
class LegRiskStateMachine
{
public:
    enum class State : uint8_t
    {
        Idle,
        Leg1Pending,    // leg 1 submitted, awaiting exchange response
        Leg2Pending,    // leg 1 filled; leg 2 submitted, awaiting response
        Leg3Pending,    // legs 1+2 filled; leg 3 submitted, awaiting response
        Complete,       // all 3 legs filled; PnL realized; zero inventory
        Unwinding,      // partial failure; unwind order submitted
        UnwindComplete, // unwind filled; loss realized; zero inventory
        Aborted,        // unwind failed; residual position; manual action required
    };

    LegRiskStateMachine() noexcept = default;

    // Start a new three-leg attempt.
    // Returns false if:
    //   • state == Aborted (residual position; explicit reset required)
    //   • needsOrderSubmission() is true (a previous attempt is in progress)
    //   • opportunity.isProfitable() == false
    // Automatically resets from Complete or UnwindComplete back to Idle.
    [[nodiscard]] bool attempt(
        const arbitrage::strategy::TriangularOpportunity& opportunity,
        const arbitrage::book::CrossRateSnapshot&          snapshot) noexcept;

    // The OrderRequest to submit next.
    // Only valid when needsOrderSubmission() returns true.
    [[nodiscard]] const OrderRequest& currentOrderRequest() const noexcept;

    // Advance the state machine with the exchange response for the current leg.
    // Called by OrderIoThread after each REST call completes.
    void onOrderResult(const OrderResult& result) noexcept;

    // True when the machine is waiting for an order submission + response.
    [[nodiscard]] bool needsOrderSubmission() const noexcept;

    [[nodiscard]] State state()        const noexcept;
    [[nodiscard]] bool  isIdle()       const noexcept;
    [[nodiscard]] bool  isComplete()   const noexcept;
    [[nodiscard]] bool  isAborted()    const noexcept;
    [[nodiscard]] bool  isTerminated() const noexcept;  // idle|complete|unwindComplete|aborted

    // Net inventory after each fill.  Zero in Idle / Complete / UnwindComplete.
    // Non-zero only in Aborted (residual position that must be manually closed).
    [[nodiscard]] int64_t netEthInventoryLots()   const noexcept;
    [[nodiscard]] int64_t netBtcInventoryLots()   const noexcept;

    // Signed PnL in USDT ticks.  Valid after Complete or UnwindComplete.
    // Negative after an unwind (unwind loss) or unprofitable complete.
    [[nodiscard]] int64_t realizedPnlUsdtTicks()  const noexcept;

    // Monotonically increasing sequence number.  Incremented at each attempt().
    [[nodiscard]] uint64_t attemptSequenceNumber() const noexcept;

private:
    State    state_{ State::Idle };
    uint64_t attemptSequenceNumber_{ 0u };

    arbitrage::strategy::TradeDirection direction_{
        arbitrage::strategy::TradeDirection::None };

    // BTC/USDT prices captured at attempt() time.
    // Used to compute leg 3 Direction B quantity and unwind PnL conversions.
    int64_t btcUsdtAskSnapshotPriceTicks_{ 0 };
    int64_t btcUsdtBidSnapshotPriceTicks_{ 0 };

    // Pre-built order requests updated as each prior leg fills.
    OrderRequest leg1Request_{};
    OrderRequest leg2Request_{};
    OrderRequest leg3Request_{};
    OrderRequest unwindRequest_{};

    // Fill results stored to size subsequent legs and compute PnL.
    OrderResult leg1Result_{};
    OrderResult leg2Result_{};

    // Cumulative position (updated on each fill).
    int64_t netEthInventoryLots_{ 0 };
    int64_t netBtcInventoryLots_{ 0 };
    int64_t realizedPnlUsdtTicks_{ 0 };

    // Points to whichever request should be submitted next.
    const OrderRequest* currentRequest_{ nullptr };

    // Converts an exact 1e-8 BTC amount to USDT ticks at the BTC/USDT bid captured at attempt().
    [[nodiscard]] int64_t btcAmountToUsdtTicks(int64_t btcAmount) const noexcept;

    // Request builders — called in order as prior legs fill.
    void buildLeg1Request(
        const arbitrage::strategy::TriangularOpportunity& opportunity,
        const arbitrage::book::CrossRateSnapshot&          snapshot) noexcept;
    void buildLeg2Request() noexcept;
    void buildLeg3Request() noexcept;
    void buildUnwindRequest(bool afterLeg2Filled) noexcept;

    // PnL helpers — called when the final leg or unwind fills.
    void computePnlOnComplete(const OrderResult& leg3Result) noexcept;
    void computePnlOnUnwind(const OrderResult& unwindResult) noexcept;
};

}  // namespace arbitrage::broker
