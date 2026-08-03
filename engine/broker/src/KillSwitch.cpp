#include "broker/inc/KillSwitch.hpp"

#include <chrono>
#include <cstdio>
#include <fcntl.h>    // ::open, O_WRONLY, O_CREAT, O_TRUNC
#include <unistd.h>   // ::pwrite, ::close

namespace arbitrage::broker {

using namespace arbitrage::exchange;

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

KillSwitch::KillSwitch(BinanceOrderRestClient* orderClient,
                       const RiskLimits&        limits)
    : orderClient_{ orderClient }
    , limits_{ limits }
{
    // Open the heartbeat file once.  Writing through a persistent fd with
    // pwrite() avoids the kernel overhead of open+close on every heartbeat.
    heartbeatFd_ = ::open("/tmp/arbitrage_heartbeat.bin",
                          O_WRONLY | O_CREAT | O_TRUNC, 0644);
}

// ---------------------------------------------------------------------------
// Destructor
// ---------------------------------------------------------------------------

KillSwitch::~KillSwitch() noexcept
{
    if (heartbeatFd_ >= 0)
    {
        ::close(heartbeatFd_);
        heartbeatFd_ = -1;
    }
}

// ---------------------------------------------------------------------------
// isTradingAllowed
// ---------------------------------------------------------------------------

bool KillSwitch::isTradingAllowed() const noexcept
{
    return !isTriggered_.load(std::memory_order_acquire);
}

// ---------------------------------------------------------------------------
// triggerKillSwitch
// ---------------------------------------------------------------------------

void KillSwitch::triggerKillSwitch() noexcept
{
    isTriggered_.store(true, std::memory_order_release);
}

// ---------------------------------------------------------------------------
// isTriggered
// ---------------------------------------------------------------------------

bool KillSwitch::isTriggered() const noexcept
{
    return isTriggered_.load(std::memory_order_acquire);
}

// ---------------------------------------------------------------------------
// updateInventory
// ---------------------------------------------------------------------------

void KillSwitch::updateInventory(SymbolId symbolId,
                                  int64_t   deltaLots,
                                  int64_t   pnlUsdtTicks) noexcept
{
    // Update per-symbol inventory (base asset).
    // ETHUSDT and ETHBTC both change ETH inventory.
    // BTCUSDT changes BTC inventory.
    // Note: for Direction A, leg2 (ETHBTC sell) reduces ETH and increases BTC.
    //       The LegRiskStateMachine passes the correct sign for each leg.
    switch (symbolId)
    {
        case SymbolId::EthUsdt:
        case SymbolId::EthBtc:
            ethInventoryLots_ += deltaLots;
            break;
        case SymbolId::BtcUsdt:
            btcInventoryLots_ += deltaLots;
            break;
        default:
            break;
    }

    cumulativePnlUsdtTicks_ += pnlUsdtTicks;

    checkRiskLimitsAndTriggerIfBreached();
}

// ---------------------------------------------------------------------------
// checkRiskLimitsAndTriggerIfBreached
// ---------------------------------------------------------------------------

void KillSwitch::checkRiskLimitsAndTriggerIfBreached() noexcept
{
    // Absolute ETH inventory check.
    const int64_t absEth =
        ethInventoryLots_ < 0 ? -ethInventoryLots_ : ethInventoryLots_;
    if (absEth > limits_.maximumEthInventoryLots)
    {
        std::fprintf(stderr,
                     "KillSwitch: ETH inventory %lld lots exceeds limit %lld — "
                     "triggering kill switch\n",
                     static_cast<long long>(ethInventoryLots_),
                     static_cast<long long>(limits_.maximumEthInventoryLots));
        triggerKillSwitch();
        return;
    }

    // Absolute BTC inventory check.
    const int64_t absBtc =
        btcInventoryLots_ < 0 ? -btcInventoryLots_ : btcInventoryLots_;
    if (absBtc > limits_.maximumBtcInventoryLots)
    {
        std::fprintf(stderr,
                     "KillSwitch: BTC inventory %lld lots exceeds limit %lld — "
                     "triggering kill switch\n",
                     static_cast<long long>(btcInventoryLots_),
                     static_cast<long long>(limits_.maximumBtcInventoryLots));
        triggerKillSwitch();
        return;
    }

    // Drawdown check: trigger if cumulative loss exceeds threshold.
    if (limits_.maximumDrawdownUsdtTicks > 0 &&
        cumulativePnlUsdtTicks_ < -limits_.maximumDrawdownUsdtTicks)
    {
        std::fprintf(stderr,
                     "KillSwitch: drawdown %lld ticks exceeds limit %lld — "
                     "triggering kill switch\n",
                     static_cast<long long>(-cumulativePnlUsdtTicks_),
                     static_cast<long long>(limits_.maximumDrawdownUsdtTicks));
        triggerKillSwitch();
    }
}

// ---------------------------------------------------------------------------
// executeEmergencyCancelAll
// ---------------------------------------------------------------------------

void KillSwitch::executeEmergencyCancelAll() noexcept
{
    triggerKillSwitch();

    if (orderClient_ == nullptr)
    {
        std::fprintf(stderr,
                     "KillSwitch: emergency cancel-all requested but no "
                     "REST client is configured (offline/test mode)\n");
        return;
    }

    std::fprintf(stderr, "KillSwitch: executing emergency cancel-all orders\n");

    // Cancel all open orders on all three symbols.
    // Each call blocks until the exchange responds.
    const uint32_t btcCancelled =
        orderClient_->cancelAllOrders(SymbolId::BtcUsdt);
    const uint32_t ethCancelled =
        orderClient_->cancelAllOrders(SymbolId::EthUsdt);
    const uint32_t ethBtcCancelled =
        orderClient_->cancelAllOrders(SymbolId::EthBtc);

    std::fprintf(stderr,
                 "KillSwitch: cancelled %u BTCUSDT, %u ETHUSDT, %u ETHBTC orders\n",
                 btcCancelled, ethCancelled, ethBtcCancelled);
}

// ---------------------------------------------------------------------------
// writeHeartbeat
// ---------------------------------------------------------------------------

void KillSwitch::writeHeartbeat() const noexcept
{
    if (heartbeatFd_ < 0)
        return;

    const uint64_t timestampMs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count()
    );

    // pwrite() writes 8 bytes at file offset 0 without moving the seek position.
    // It is async-signal-safe and never blocks on a local filesystem.
    ::pwrite(heartbeatFd_, &timestampMs, sizeof(timestampMs), 0);
}

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------

int64_t KillSwitch::ethInventoryLots() const noexcept
{
    return ethInventoryLots_;
}

int64_t KillSwitch::btcInventoryLots() const noexcept
{
    return btcInventoryLots_;
}

int64_t KillSwitch::cumulativePnlUsdtTicks() const noexcept
{
    return cumulativePnlUsdtTicks_;
}

}  // namespace arbitrage::broker
