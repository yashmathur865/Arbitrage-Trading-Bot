#include "broker/inc/LegRiskStateMachine.hpp"
#include "exchange/inc/BinanceTypes.hpp"
#include "exchange/inc/PrecisionTable.hpp"

namespace arbitrage::broker {

using namespace arbitrage::exchange;
using namespace arbitrage::book;
using namespace arbitrage::strategy;

namespace {

// ETHBTC fill amounts are BTC at kBtcAmountScale (1e-8).  BTC lots (the BTCUSDT order
// quantity scale) are a power-of-ten coarsening of it, so each lot is an exact whole
// number of amount units.
[[nodiscard]] int64_t amountUnitsPerBtcLot() noexcept
{
    return kBtcAmountScale / precision().btcLot;
}

// Received BTC counts down (never plan to sell more than arrived); spent BTC counts
// up (never understate what left the account).
[[nodiscard]] int64_t btcAmountToLotsDown(int64_t amount) noexcept
{
    return amount / amountUnitsPerBtcLot();
}

[[nodiscard]] int64_t btcAmountToLotsUp(int64_t amount) noexcept
{
    const int64_t unit = amountUnitsPerBtcLot();
    return (amount + unit - 1) / unit;
}

[[nodiscard]] int64_t btcLotsToAmount(int64_t lots) noexcept
{
    return lots * amountUnitsPerBtcLot();
}

}  // namespace

// ---------------------------------------------------------------------------
// attempt
// ---------------------------------------------------------------------------

bool LegRiskStateMachine::attempt(
    const TriangularOpportunity& opportunity,
    const CrossRateSnapshot&     snapshot) noexcept
{
    if (state_ == State::Aborted)
        return false;
    if (needsOrderSubmission())
        return false;
    if (!opportunity.isProfitable())
        return false;

    ++attemptSequenceNumber_;
    direction_                    = opportunity.direction;
    btcUsdtAskSnapshotPriceTicks_ = snapshot.btcUsdtBestAskPriceTicks;
    btcUsdtBidSnapshotPriceTicks_ = snapshot.btcUsdtBestBidPriceTicks;
    netEthInventoryLots_          = 0;
    netBtcInventoryLots_          = 0;
    realizedPnlUsdtTicks_         = 0;

    buildLeg1Request(opportunity, snapshot);
    currentRequest_ = &leg1Request_;
    state_          = State::Leg1Pending;
    return true;
}

// ---------------------------------------------------------------------------
// currentOrderRequest
// ---------------------------------------------------------------------------

const OrderRequest& LegRiskStateMachine::currentOrderRequest() const noexcept
{
    return *currentRequest_;
}

// ---------------------------------------------------------------------------
// onOrderResult
// ---------------------------------------------------------------------------

void LegRiskStateMachine::onOrderResult(const OrderResult& result) noexcept
{
    const bool filled = (result.status == OrderStatus::Filled      ||
                         result.status == OrderStatus::PartiallyFilled);

    switch (state_)
    {
        // ------------------------------------------------------------------
        case State::Leg1Pending:
            if (!filled)
            {
                // Rejected before any execution — no money at risk.
                state_          = State::Idle;
                currentRequest_ = nullptr;
            }
            else
            {
                leg1Result_          = result;
                netEthInventoryLots_ += result.executedQuantityLots;

                if (direction_ == TradeDirection::BToA)
                {
                    // BUY ETHBTC: the quote asset is BTC, an exact 1e-8 amount.
                    netBtcInventoryLots_ -= btcAmountToLotsUp(result.cumulativeQuoteQuantityTicks);
                }

                buildLeg2Request();
                currentRequest_ = &leg2Request_;
                state_          = State::Leg2Pending;
            }
            break;

        // ------------------------------------------------------------------
        case State::Leg2Pending:
            if (!filled)
            {
                // Leg 2 rejected — unwind residual ETH (all of leg 1).
                buildUnwindRequest(false);
                currentRequest_ = &unwindRequest_;
                state_          = State::Unwinding;
            }
            else
            {
                leg2Result_          = result;
                netEthInventoryLots_ -= result.executedQuantityLots;

                if (direction_ == TradeDirection::AToB)
                {
                    // SELL ETHBTC: BTC received, an exact 1e-8 amount.
                    netBtcInventoryLots_ += btcAmountToLotsDown(result.cumulativeQuoteQuantityTicks);
                }

                if (result.status == OrderStatus::PartiallyFilled)
                {
                    // Leg 2 only partially executed: residual ETH remains in inventory.
                    // Unwind the residual rather than proceeding with an under-sized leg 3.
                    // Any BTC received from the partial fill is tracked by KillSwitch but
                    // not closed by this state machine (accepted minor residual).
                    buildUnwindRequest(false);  // quantity = netEthInventoryLots_ (residual)
                    currentRequest_ = &unwindRequest_;
                    state_          = State::Unwinding;
                }
                else
                {
                    buildLeg3Request();
                    currentRequest_ = &leg3Request_;
                    state_          = State::Leg3Pending;
                }
            }
            break;

        // ------------------------------------------------------------------
        case State::Leg3Pending:
            if (!filled)
            {
                // Leg 3 failed after legs 1+2 already filled — unwind net position.
                buildUnwindRequest(true);
                currentRequest_ = &unwindRequest_;
                state_          = State::Unwinding;
            }
            else
            {
                if (direction_ == TradeDirection::AToB)
                {
                    // SELL BTCUSDT: BTC sold, USDT received.
                    netBtcInventoryLots_ -= result.executedQuantityLots;
                }
                else
                {
                    // BUY BTCUSDT: BTC bought, USDT spent.
                    netBtcInventoryLots_ += result.executedQuantityLots;
                }
                computePnlOnComplete(result);
                currentRequest_ = nullptr;
                state_          = State::Complete;
            }
            break;

        // ------------------------------------------------------------------
        case State::Unwinding:
            if (!filled)
            {
                // Unwind failed — residual position, manual intervention required.
                state_          = State::Aborted;
                currentRequest_ = nullptr;
            }
            else
            {
                // Apply the unwind fill to the inventory.
                if (unwindRequest_.symbolId == SymbolId::EthUsdt ||
                    unwindRequest_.symbolId == SymbolId::EthBtc)
                {
                    if (unwindRequest_.side == OrderSide::Sell)
                        netEthInventoryLots_ -= result.executedQuantityLots;
                    else
                        netEthInventoryLots_ += result.executedQuantityLots;
                }
                else if (unwindRequest_.symbolId == SymbolId::BtcUsdt)
                {
                    if (unwindRequest_.side == OrderSide::Sell)
                        netBtcInventoryLots_ -= result.executedQuantityLots;
                    else
                        netBtcInventoryLots_ += result.executedQuantityLots;
                }
                computePnlOnUnwind(result);
                currentRequest_ = nullptr;
                state_          = State::UnwindComplete;
            }
            break;

        default:
            break;
    }
}

// ---------------------------------------------------------------------------
// State predicates
// ---------------------------------------------------------------------------

bool LegRiskStateMachine::needsOrderSubmission() const noexcept
{
    return state_ == State::Leg1Pending ||
           state_ == State::Leg2Pending ||
           state_ == State::Leg3Pending ||
           state_ == State::Unwinding;
}

LegRiskStateMachine::State LegRiskStateMachine::state() const noexcept
{
    return state_;
}

bool LegRiskStateMachine::isIdle()       const noexcept { return state_ == State::Idle;       }
bool LegRiskStateMachine::isComplete()   const noexcept { return state_ == State::Complete;   }
bool LegRiskStateMachine::isAborted()    const noexcept { return state_ == State::Aborted;    }

bool LegRiskStateMachine::isTerminated() const noexcept
{
    return state_ == State::Idle          ||
           state_ == State::Complete      ||
           state_ == State::UnwindComplete ||
           state_ == State::Aborted;
}

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------

int64_t  LegRiskStateMachine::netEthInventoryLots()   const noexcept { return netEthInventoryLots_;  }
int64_t  LegRiskStateMachine::netBtcInventoryLots()   const noexcept { return netBtcInventoryLots_;  }
int64_t  LegRiskStateMachine::realizedPnlUsdtTicks()  const noexcept { return realizedPnlUsdtTicks_; }
uint64_t LegRiskStateMachine::attemptSequenceNumber() const noexcept { return attemptSequenceNumber_; }

// ---------------------------------------------------------------------------
// buildLeg1Request
// ---------------------------------------------------------------------------

void LegRiskStateMachine::buildLeg1Request(
    const TriangularOpportunity& opportunity,
    const CrossRateSnapshot&     snapshot) noexcept
{
    leg1Request_ = {};
    const PrecisionTable& scales = precision();

    if (direction_ == TradeDirection::AToB)
    {
        // Direction A: BUY ETHUSDT — spend USDT, receive ETH.
        // ETH lots = notionalUsdtTicks × ethLot / ethUsdtAskPriceTicks
        leg1Request_.symbolId = SymbolId::EthUsdt;
        leg1Request_.side     = OrderSide::Buy;
        if (snapshot.ethUsdtBestAskPriceTicks > 0)
        {
            leg1Request_.quantityLots = static_cast<int64_t>(
                static_cast<__int128>(opportunity.maximumNotionalUsdtTicks) *
                scales.ethLot /
                snapshot.ethUsdtBestAskPriceTicks);
        }
    }
    else
    {
        // Direction B: BUY ETHBTC — spend BTC, receive ETH.
        // ETH lots = notionalUsdtTicks × ethBtcPrice × ethLot
        //            / (btcUsdtAskPriceTicks × ethBtcAskPriceTicks)
        leg1Request_.symbolId = SymbolId::EthBtc;
        leg1Request_.side     = OrderSide::Buy;
        if (snapshot.btcUsdtBestAskPriceTicks > 0 && snapshot.ethBtcBestAskPriceTicks > 0)
        {
            leg1Request_.quantityLots = static_cast<int64_t>(
                static_cast<__int128>(opportunity.maximumNotionalUsdtTicks) *
                scales.ethBtcPrice *
                scales.ethLot /
                (static_cast<__int128>(snapshot.btcUsdtBestAskPriceTicks) *
                 snapshot.ethBtcBestAskPriceTicks));
        }
    }
}

// ---------------------------------------------------------------------------
// buildLeg2Request
// ---------------------------------------------------------------------------

void LegRiskStateMachine::buildLeg2Request() noexcept
{
    leg2Request_ = {};

    if (direction_ == TradeDirection::AToB)
    {
        // Direction A: SELL ETHBTC — sell ETH received in leg 1 for BTC.
        // Quantity = exact ETH lots that were actually filled in leg 1.
        leg2Request_.symbolId     = SymbolId::EthBtc;
        leg2Request_.side         = OrderSide::Sell;
        leg2Request_.quantityLots = leg1Result_.executedQuantityLots;
    }
    else
    {
        // Direction B: SELL ETHUSDT — sell ETH received in leg 1 for USDT.
        leg2Request_.symbolId     = SymbolId::EthUsdt;
        leg2Request_.side         = OrderSide::Sell;
        leg2Request_.quantityLots = leg1Result_.executedQuantityLots;
    }
}

// ---------------------------------------------------------------------------
// buildLeg3Request
// ---------------------------------------------------------------------------

void LegRiskStateMachine::buildLeg3Request() noexcept
{
    leg3Request_ = {};

    if (direction_ == TradeDirection::AToB)
    {
        // Direction A: SELL BTCUSDT — sell BTC received from leg 2 (SELL ETHBTC).
        // The ETHBTC quote amount is an exact 1e-8 BTC amount; converting it to lots
        // rounds DOWN, so this never asks to sell more BTC than leg 2 delivered and the
        // result is a whole number of lots (a valid BTCUSDT quantity increment).
        leg3Request_.symbolId     = SymbolId::BtcUsdt;
        leg3Request_.side         = OrderSide::Sell;
        leg3Request_.quantityLots = btcAmountToLotsDown(leg2Result_.cumulativeQuoteQuantityTicks);
    }
    else
    {
        // Direction B: BUY BTCUSDT — buy BTC with USDT received from leg 2 (SELL ETHUSDT).
        // cumulativeQuoteQuantityTicks for ETHUSDT is USDT ticks.
        // BTC lots = USDT ticks × btcLot / btcUsdtAsk
        //
        // Safety margin (10 bps): the snapshot ask price was captured at attempt() time,
        // ~100-300 ms before this request is built.  If BTC/USDT moved up during that
        // time, requesting the full computed lots would exceed the available USDT balance
        // and Binance returns INSUFFICIENT_BALANCE.  Buying 0.1% fewer lots is
        // always safe — the residual USDT stays in the account.
        leg3Request_.symbolId = SymbolId::BtcUsdt;
        leg3Request_.side     = OrderSide::Buy;
        if (btcUsdtAskSnapshotPriceTicks_ > 0)
        {
            leg3Request_.quantityLots = static_cast<int64_t>(
                static_cast<__int128>(leg2Result_.cumulativeQuoteQuantityTicks) *
                precision().btcLot *
                999LL /
                (static_cast<__int128>(btcUsdtAskSnapshotPriceTicks_) * 1000LL));
        }
    }
}

// ---------------------------------------------------------------------------
// buildUnwindRequest
// ---------------------------------------------------------------------------

void LegRiskStateMachine::buildUnwindRequest(bool afterLeg2Filled) noexcept
{
    unwindRequest_ = {};

    if (!afterLeg2Filled)
    {
        // Sell the current net ETH position back to the opening quote currency.
        // Using netEthInventoryLots_ (not leg1Result_.executedQuantityLots) handles
        // both the full-rejection case (residual = all of leg 1) and the partial-fill
        // case (residual = leg1.executed - leg2.partially_executed).
        const int64_t residualEthLots =
            (netEthInventoryLots_ >= 0) ? netEthInventoryLots_ : -netEthInventoryLots_;

        if (direction_ == TradeDirection::AToB)
        {
            // Leg 1 was BUY ETHUSDT → unwind: SELL ETHUSDT.
            unwindRequest_.symbolId     = SymbolId::EthUsdt;
            unwindRequest_.side         = OrderSide::Sell;
            unwindRequest_.quantityLots = residualEthLots;
        }
        else
        {
            // Leg 1 was BUY ETHBTC → unwind: SELL ETHBTC.
            unwindRequest_.symbolId     = SymbolId::EthBtc;
            unwindRequest_.side         = OrderSide::Sell;
            unwindRequest_.quantityLots = residualEthLots;
        }
    }
    else
    {
        // Unwind net position after legs 1+2 filled: use the same symbol, side, and
        // quantity that leg 3 would have used.  leg3Request_ is already built.
        unwindRequest_.symbolId     = leg3Request_.symbolId;
        unwindRequest_.side         = leg3Request_.side;
        unwindRequest_.quantityLots = leg3Request_.quantityLots;
    }
}

// ---------------------------------------------------------------------------
// btcAmountToUsdtTicks — exact 1e-8 BTC amount at the snapshot BTC/USDT bid.
// ---------------------------------------------------------------------------

int64_t LegRiskStateMachine::btcAmountToUsdtTicks(int64_t btcAmount) const noexcept
{
    return static_cast<int64_t>(
        static_cast<__int128>(btcAmount) * btcUsdtBidSnapshotPriceTicks_ / kBtcAmountScale);
}

// ---------------------------------------------------------------------------
// computePnlOnComplete
// ---------------------------------------------------------------------------

void LegRiskStateMachine::computePnlOnComplete(const OrderResult& leg3Result) noexcept
{
    if (direction_ == TradeDirection::AToB)
    {
        // USDT received (leg 3 SELL BTCUSDT cumulativeQuoteQty) minus
        // USDT spent (leg 1 BUY ETHUSDT cumulativeQuoteQty).
        // Both are in USDT ticks (factor 100), correctly parsed.
        realizedPnlUsdtTicks_ =
            leg3Result.cumulativeQuoteQuantityTicks -
            leg1Result_.cumulativeQuoteQuantityTicks;
    }
    else
    {
        // BTC bought (leg 3 BUY BTCUSDT executedQty, in lots) minus BTC spent (leg 1
        // BUY ETHBTC quote amount, exact 1e-8), valued at the snapshot BTC/USDT bid.
        const int64_t btcBoughtAmount = btcLotsToAmount(leg3Result.executedQuantityLots);
        const int64_t btcSpentAmount  = leg1Result_.cumulativeQuoteQuantityTicks;
        realizedPnlUsdtTicks_         = btcAmountToUsdtTicks(btcBoughtAmount - btcSpentAmount);
    }
}

// ---------------------------------------------------------------------------
// computePnlOnUnwind
// ---------------------------------------------------------------------------

void LegRiskStateMachine::computePnlOnUnwind(const OrderResult& unwindResult) noexcept
{
    if (direction_ == TradeDirection::AToB)
    {
        // Unwind is either SELL ETHUSDT (after leg 2 fail) or SELL BTCUSDT (after leg 3 fail).
        // In both cases the quote currency is USDT.
        // PnL = USDT received from unwind - USDT originally spent in leg 1.
        realizedPnlUsdtTicks_ =
            unwindResult.cumulativeQuoteQuantityTicks -
            leg1Result_.cumulativeQuoteQuantityTicks;
    }
    else
    {
        // Direction B: unwind is SELL ETHBTC (after leg 2 fail) or BUY BTCUSDT (after leg 3 fail).
        int64_t btcReceivedAmount = 0;
        if (unwindRequest_.symbolId == SymbolId::EthBtc &&
            unwindRequest_.side     == OrderSide::Sell)
        {
            // Sold ETH back for BTC: BTC received is the exact quote amount.
            btcReceivedAmount = unwindResult.cumulativeQuoteQuantityTicks;
        }
        else
        {
            // Bought BTC back with USDT: BTC received = executed lots.
            btcReceivedAmount = btcLotsToAmount(unwindResult.executedQuantityLots);
        }
        const int64_t btcSpentAmount = leg1Result_.cumulativeQuoteQuantityTicks;
        realizedPnlUsdtTicks_        = btcAmountToUsdtTicks(btcReceivedAmount - btcSpentAmount);
    }
}

}  // namespace arbitrage::broker
