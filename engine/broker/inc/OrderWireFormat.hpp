#pragma once

// OrderWireFormat.hpp — exact conversion between the engine's scaled integers and
// the decimal strings Binance sends and receives.
//
// One implementation shared by the REST client, the WebSocket order client and
// the user-data stream, so quantities are formatted and fills are parsed with
// the same precision table everywhere.  No floating point.

#include "broker/inc/OrderTypes.hpp"
#include "exchange/inc/DecimalString.hpp"
#include "exchange/inc/PrecisionTable.hpp"

#include <cstdint>
#include <string_view>

namespace arbitrage::broker {

// Formats an order quantity at the symbol's lot scale, e.g. 160 lots of BTC
// -> "0.00160".  Returns characters written, or 0 on invalid input.
[[nodiscard]] inline int formatOrderQuantity(
    arbitrage::exchange::SymbolId symbolId,
    int64_t                       quantityLots,
    char*                         buffer,
    std::size_t                   bufferSize) noexcept
{
    return arbitrage::exchange::formatScaledDecimal(
        quantityLots,
        arbitrage::exchange::precision().quantityFactor(symbolId),
        buffer, bufferSize);
}

// Fills the quantity-related fields of `result` from Binance's decimal strings.
//
//   executedQty          base asset  -> executedQuantityLots (symbol lot scale).
//                        Rounded down; digits finer than the scale set
//                        kResultInexactQuantity (a precision-table mismatch).
//   cummulativeQuoteQty  quote asset -> cumulativeQuoteQuantityTicks in the
//                        symbol's QUOTE scale (USDT ticks, or BTC lots for ETHBTC).
//                        A BUY's quote amount is money spent and rounds UP; a
//                        SELL's is money received and rounds DOWN, so rounding
//                        never overstates PnL or over-commits to the next leg.
//   avgFillPriceTicks    quote / base, in the symbol's price scale.
inline void applyFilledAmounts(
    arbitrage::exchange::SymbolId symbolId,
    OrderSide                     side,
    std::string_view              executedQuantityText,
    std::string_view              quoteQuantityText,
    OrderResult&                  result) noexcept
{
    using namespace arbitrage::exchange;
    const PrecisionTable& scales = precision();

    if (!executedQuantityText.empty())
    {
        const ScaledDecimal executed =
            parseScaledDecimal(executedQuantityText, scales.quantityFactor(symbolId), Rounding::Down);
        if (executed.ok())
        {
            result.executedQuantityLots = executed.value;
            if (executed.inexact)
                result.flags |= kResultInexactQuantity;
        }
        else
        {
            result.flags |= kResultInexactQuantity;   // unparseable executed quantity: do not trust it
        }
    }

    if (!quoteQuantityText.empty())
    {
        const Rounding rounding = (side == OrderSide::Buy) ? Rounding::Up : Rounding::Down;
        const ScaledDecimal quote =
            parseScaledDecimal(quoteQuantityText, scales.quoteFactor(symbolId), rounding);
        if (quote.ok())
            result.cumulativeQuoteQuantityTicks = quote.value;
    }

    if (result.executedQuantityLots > 0 && result.cumulativeQuoteQuantityTicks > 0)
    {
        result.avgFillPriceTicks = static_cast<int64_t>(
            static_cast<__int128>(result.cumulativeQuoteQuantityTicks) *
            scales.quantityFactor(symbolId) * scales.priceFactor(symbolId) /
            (static_cast<__int128>(result.executedQuantityLots) * scales.quoteFactor(symbolId)));
    }
}

// Reads a Binance error object: ... "code":-1013,"msg":"Filter failure: LOT_SIZE" ...
// Returns true when an error code was present.  `isFilterFailure` is set for
// rejections caused by a symbol trading-rule filter (LOT_SIZE, NOTIONAL, ...),
// which is the exchange telling us our model of its rules is wrong.
[[nodiscard]] inline bool parseExchangeError(
    std::string_view body,
    int32_t&         code,
    bool&            isFilterFailure) noexcept
{
    code            = 0;
    isFilterFailure = false;

    const std::size_t codePosition = body.find("\"code\":");
    if (codePosition == std::string_view::npos)
        return false;

    std::size_t index = codePosition + 7u;
    bool        negative = false;
    if (index < body.size() && body[index] == '-')
    {
        negative = true;
        ++index;
    }
    int64_t magnitude = 0;
    std::size_t digits = 0;
    while (index < body.size() && body[index] >= '0' && body[index] <= '9' && digits < 9u)
    {
        magnitude = magnitude * 10 + (body[index] - '0');
        ++index;
        ++digits;
    }
    if (digits == 0u)
        return false;

    code = static_cast<int32_t>(negative ? -magnitude : magnitude);
    isFilterFailure = (body.find("Filter failure") != std::string_view::npos);
    return code != 0;
}

}  // namespace arbitrage::broker
