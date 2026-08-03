#pragma once

// BalanceChecker.hpp — query account free balances before trading.
//
// Calls GET /api/v3/account at startup and exposes per-asset free balances.
// canAttemptTrade() guards against INSUFFICIENT_BALANCE rejections by verifying
// that the account holds at least 105% of the estimated first-leg notional
// (5% safety margin for price movement between balance fetch and order submit).
//
// Balance is fetched once at start() time.  A stale balance read is acceptable
// since OrderIoThread already handles fills/rejections gracefully.
//
// Implementation in BalanceChecker.cpp.

#include "book/inc/CrossRateSnapshot.hpp"
#include "broker/inc/BinanceAuthenticator.hpp"
#include "exchange/inc/BinanceTypes.hpp"
#include "strategy/inc/TriangularOpportunity.hpp"

#include <cstdint>

namespace arbitrage::broker {

// ---------------------------------------------------------------------------
struct AccountBalance
{
    int64_t usdtFreeQuantityTicks{ 0 };  // USDT × kPriceFactor_BtcUsdt (100)
    int64_t ethFreeQuantityLots{ 0 };    // ETH lots (× kQuantityFactor_EthUsdt)
    int64_t btcFreeQuantityLots{ 0 };    // BTC lots (× kQuantityFactor_BtcUsdt)
    bool    loaded{ false };
};

// ---------------------------------------------------------------------------
class BalanceChecker
{
public:
    BalanceChecker(const BinanceAuthenticator& authenticator, bool useTestnet);

    // Fetch and store the current account free balances.
    // Returns false if the request fails (caller logs and continues with trading).
    [[nodiscard]] bool refresh() noexcept;

    // True when the account has sufficient free balance for the first leg.
    // Uses a 105% safety margin over the estimated first-leg notional.
    [[nodiscard]] bool canAttemptTrade(
        const arbitrage::strategy::TriangularOpportunity& opportunity,
        const arbitrage::book::CrossRateSnapshot&          snapshot) const noexcept;

    [[nodiscard]] const AccountBalance& balance() const noexcept;

private:
    const BinanceAuthenticator& authenticator_;
    bool                        useTestnet_;
    AccountBalance              balance_{};
};

}  // namespace arbitrage::broker
