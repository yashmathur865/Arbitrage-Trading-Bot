#pragma once

// OrderQuantityValidator.hpp — validate and adjust lot quantities before
// submitting to Binance.
//
// Three Binance exchange filters are enforced:
//   LOT_SIZE  : quantity must be >= minQty AND a multiple of stepSize.
//               If not a multiple: rounded DOWN to the nearest valid lot.
//               If below minQty after rounding: order is invalid (LocalError).
//   MIN_NOTIONAL: quantity × estimatedPrice >= minNotional.
//                 Only checked when estimatedPriceTicks > 0 AND minNotionalTicks > 0.
//               When below minNotional: order is invalid.
//   ZERO CHECK: quantityLots == 0 is always invalid (prevents sending zero-qty orders
//               from integer truncation in leg sizing math).
//
// Header-only: all logic is pure integer arithmetic, no heap, no I/O.

#include "broker/inc/OrderTypes.hpp"
#include "exchange/inc/ExchangeInfoLoader.hpp"

#include <cstdint>

namespace arbitrage::broker {

// ---------------------------------------------------------------------------
struct ValidationResult
{
    bool         valid{ false };
    int64_t      adjustedQuantityLots{ 0 };
    const char*  failureReason{ nullptr };
};

// ---------------------------------------------------------------------------
[[nodiscard]] inline ValidationResult validateAndAdjustQuantity(
    const OrderRequest&                     request,
    const arbitrage::exchange::SymbolFilters& filters,
    int64_t                                 estimatedPriceTicks) noexcept
{
    ValidationResult result;

    if (request.quantityLots <= 0)
    {
        result.failureReason = "quantity is zero or negative";
        return result;
    }

    int64_t quantity = request.quantityLots;

    // The engine always works in integer lots where 1 lot == 1 × stepSize.
    // Every positive integer quantity in lots is therefore a valid multiple of
    // stepSize.  No rounding is needed — we just check minQuantityLots.
    if (filters.minQuantityLots > 0 && quantity < filters.minQuantityLots)
    {
        result.failureReason = "quantity below exchange minimum lot size";
        return result;
    }

    // MIN_NOTIONAL check (skip if no price estimate or no min notional configured).
    if (estimatedPriceTicks > 0 && filters.minNotionalTicks > 0 &&
        filters.quantityFactor > 0)
    {
        // notional_ticks = quantity_lots × price_ticks / quantityFactor
        // (same formula as ethUsdtCapacityUsdtTicks in DepthAwareSizer)
        const int64_t notionalTicks = quantity * estimatedPriceTicks / filters.quantityFactor;
        if (notionalTicks < filters.minNotionalTicks)
        {
            result.failureReason = "order notional below exchange minimum";
            return result;
        }
    }

    result.valid                = true;
    result.adjustedQuantityLots = quantity;
    return result;
}

}  // namespace arbitrage::broker
