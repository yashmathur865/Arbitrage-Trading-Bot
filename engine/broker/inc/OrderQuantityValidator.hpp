#pragma once

// OrderQuantityValidator.hpp — validate and adjust an order quantity against the
// exchange's trading rules before it is sent.
//
// Binance MARKET orders must satisfy every one of these (OrderLimits is derived
// from the live exchangeInfo, see ExchangeRules.hpp):
//
//   step      quantity is a multiple of the step (LOT_SIZE, and MARKET_LOT_SIZE when
//             it is enabled).  A quantity that is not is ROUNDED DOWN: selling or
//             buying slightly less is always safe; the remainder is dust.
//   minimum   quantity >= minQty after rounding.
//   maximum   quantity <= maxQty.  A quantity above it is a sizing error, not
//             something to clamp silently.
//   notional  quantity × price within [minNotional, maxNotional].  MARKET orders
//             are priced off the exchange's short-term average, not our book, so
//             the check uses a safety margin on the minimum.
//
// "One lot is one step" is NOT assumed: the precision scale and the increment are
// separate.  Header-only, pure integer arithmetic, no heap, no I/O.

#include "broker/inc/OrderTypes.hpp"
#include "exchange/inc/ExchangeRules.hpp"
#include "exchange/inc/PrecisionTable.hpp"

#include <cstdint>

namespace arbitrage::broker {

enum class ValidationFailure : uint8_t
{
    None,
    ZeroOrNegativeQuantity,
    RulesUnavailable,
    BelowMinimumAfterStepRounding,
    AboveMaximumQuantity,
    BelowMinimumNotional,
    AboveMaximumNotional,
};

[[nodiscard]] constexpr const char* validationFailureToString(ValidationFailure failure) noexcept
{
    switch (failure)
    {
        case ValidationFailure::None:                          return "none";
        case ValidationFailure::ZeroOrNegativeQuantity:        return "quantity is zero or negative";
        case ValidationFailure::RulesUnavailable:              return "exchange rules are not available";
        case ValidationFailure::BelowMinimumAfterStepRounding: return "quantity below exchange minimum after rounding to step";
        case ValidationFailure::AboveMaximumQuantity:          return "quantity above exchange maximum";
        case ValidationFailure::BelowMinimumNotional:          return "order notional below exchange minimum";
        case ValidationFailure::AboveMaximumNotional:          return "order notional above exchange maximum";
    }
    return "unknown";
}

struct ValidationResult
{
    bool              valid{ false };
    int64_t           adjustedQuantityLots{ 0 };
    ValidationFailure failure{ ValidationFailure::None };

    [[nodiscard]] const char* failureReason() const noexcept
    {
        return validationFailureToString(failure);
    }
};

// Margin on the minimum notional, in basis points.  Binance prices a MARKET order
// off its own reference price, which can differ from our best bid/ask; requiring
// a little more than the minimum avoids rejects at the boundary.
inline constexpr int64_t kNotionalSafetyBasisPoints = 100;   // 1%

// `estimatedPriceTicks` is the best price on the side we trade, in the symbol's
// price scale; 0 means "no estimate", which skips the notional check (the exchange
// still enforces it, and a filter rejection reaches the rules guard).
[[nodiscard]] inline ValidationResult validateAndAdjustQuantity(
    const OrderRequest&                   request,
    const arbitrage::exchange::OrderLimits& limits,
    int64_t                               estimatedPriceTicks) noexcept
{
    ValidationResult result;

    if (request.quantityLots <= 0)
    {
        result.failure = ValidationFailure::ZeroOrNegativeQuantity;
        return result;
    }
    if (!limits.valid || limits.stepLots < 1)
    {
        result.failure = ValidationFailure::RulesUnavailable;
        return result;
    }

    // Round down to a whole number of steps.
    const int64_t quantity = request.quantityLots - (request.quantityLots % limits.stepLots);

    if (quantity < limits.minQuantityLots)
    {
        result.failure = ValidationFailure::BelowMinimumAfterStepRounding;
        return result;
    }
    if (quantity > limits.maxQuantityLots)
    {
        result.failure = ValidationFailure::AboveMaximumQuantity;
        return result;
    }

    if (estimatedPriceTicks > 0)
    {
        const int64_t quantityFactor =
            arbitrage::exchange::precision().quantityFactor(request.symbolId);

        // quantity (lots) × price (ticks) / quantityFactor = notional in price ticks.
        const __int128 notional =
            static_cast<__int128>(quantity) * estimatedPriceTicks / quantityFactor;

        if (limits.enforceMinNotional)
        {
            const __int128 required =
                static_cast<__int128>(limits.minNotionalQuote) *
                (10'000 + kNotionalSafetyBasisPoints) / 10'000;
            if (notional < required)
            {
                result.failure = ValidationFailure::BelowMinimumNotional;
                return result;
            }
        }
        if (limits.enforceMaxNotional && notional > limits.maxNotionalQuote)
        {
            result.failure = ValidationFailure::AboveMaximumNotional;
            return result;
        }
    }

    result.valid                = true;
    result.adjustedQuantityLots = quantity;
    return result;
}

}  // namespace arbitrage::broker
