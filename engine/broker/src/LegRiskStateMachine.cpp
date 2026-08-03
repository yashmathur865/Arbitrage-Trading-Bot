#include "broker/inc/LegRiskStateMachine.hpp"
#include "exchange/inc/BinanceTypes.hpp"

namespace arbitrage::broker {

using namespace arbitrage::exchange;
using namespace arbitrage::book;
using namespace arbitrage::strategy;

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
                    // BUY ETHBTC: BTC spent = cumulativeQuoteQty_parsed × 1000.
                    // cumulativeQuoteQty was parsed with factor 100 (see BinanceOrderRestClient.cpp);
                    // correct to BTC lots: × (kQuantityFactor_BtcUsdt / 100) = × 1000.
                    netBtcInventoryLots_ -=
                        result.cumulativeQuoteQuantityTicks *
                        (kQuantityFactor_BtcUsdt / 100LL);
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
                    // SELL ETHBTC: BTC received = cumulativeQuoteQty_parsed × 1000.
                    netBtcInventoryLots_ +=
                        result.cumulativeQuoteQuantityTicks *
                        (kQuantityFactor_BtcUsdt / 100LL);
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

    if (direction_ == TradeDirection::AToB)
    {
        // Direction A: BUY ETHUSDT — spend USDT, receive ETH.
        // ETH lots = notionalUsdtTicks × kQuantityFactor_EthUsdt / ethUsdtAskPriceTicks
        leg1Request_.symbolId = SymbolId::EthUsdt;
        leg1Request_.side     = OrderSide::Buy;
        if (snapshot.ethUsdtBestAskPriceTicks > 0)
        {
            leg1Request_.quantityLots =
                opportunity.maximumNotionalUsdtTicks *
                kQuantityFactor_EthUsdt /
                snapshot.ethUsdtBestAskPriceTicks;
        }
    }
    else
    {
        // Direction B: BUY ETHBTC — spend BTC, receive ETH.
        // ETH lots = notionalUsdtTicks × kPriceFactor_EthBtc × kQuantityFactor_EthBtc
        //            / (btcUsdtAskPriceTicks × ethBtcAskPriceTicks)
        // Intermediate product can exceed int64_t → __int128.
        leg1Request_.symbolId = SymbolId::EthBtc;
        leg1Request_.side     = OrderSide::Buy;
        if (snapshot.btcUsdtBestAskPriceTicks > 0 && snapshot.ethBtcBestAskPriceTicks > 0)
        {
            leg1Request_.quantityLots = static_cast<int64_t>(
                static_cast<__int128>(opportunity.maximumNotionalUsdtTicks) *
                kPriceFactor_EthBtc *
                kQuantityFactor_EthBtc /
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
        // cumulativeQuoteQuantityTicks for ETHBTC was parsed with factor 100
        // (see BinanceOrderRestClient.cpp comment).  Correct to BTC lots:
        // BTC lots = ticks × kQuantityFactor_BtcUsdt / 100 = ticks × 1000.
        leg3Request_.symbolId     = SymbolId::BtcUsdt;
        leg3Request_.side         = OrderSide::Sell;
        leg3Request_.quantityLots =
            leg2Result_.cumulativeQuoteQuantityTicks *
            (kQuantityFactor_BtcUsdt / 100LL);
    }
    else
    {
        // Direction B: BUY BTCUSDT — buy BTC with USDT received from leg 2 (SELL ETHUSDT).
        // cumulativeQuoteQuantityTicks for ETHUSDT was parsed with factor 100 (correct).
        // BTC lots = USDT ticks × kQuantityFactor_BtcUsdt / btcUsdtAsk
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
                kQuantityFactor_BtcUsdt *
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
        // BTC received (leg 3 BUY BTCUSDT executedQty) minus
        // BTC spent (leg 1 BUY ETHBTC cumulativeQuoteQty × 1000).
        // Convert net BTC lots to USDT ticks using the snapshot BTC/USDT bid price.
        const int64_t btcBoughtLots =
            leg3Result.executedQuantityLots;
        const int64_t btcSpentLots  =
            leg1Result_.cumulativeQuoteQuantityTicks * (kQuantityFactor_BtcUsdt / 100LL);
        const int64_t netBtcLots    = btcBoughtLots - btcSpentLots;
        realizedPnlUsdtTicks_       =
            netBtcLots * btcUsdtBidSnapshotPriceTicks_ / kQuantityFactor_BtcUsdt;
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
        int64_t btcReceivedLots = 0;
        if (unwindRequest_.symbolId == SymbolId::EthBtc &&
            unwindRequest_.side     == OrderSide::Sell)
        {
            // Sold ETH back for BTC: BTC received = cumulativeQuoteQty × 1000.
            btcReceivedLots =
                unwindResult.cumulativeQuoteQuantityTicks * (kQuantityFactor_BtcUsdt / 100LL);
        }
        else
        {
            // Bought BTC back with USDT: BTC received = executedQuantityLots.
            btcReceivedLots = unwindResult.executedQuantityLots;
        }
        const int64_t btcSpentLots  =
            leg1Result_.cumulativeQuoteQuantityTicks * (kQuantityFactor_BtcUsdt / 100LL);
        const int64_t netBtcLots    = btcReceivedLots - btcSpentLots;
        realizedPnlUsdtTicks_       =
            netBtcLots * btcUsdtBidSnapshotPriceTicks_ / kQuantityFactor_BtcUsdt;
    }
}

}  // namespace arbitrage::broker
