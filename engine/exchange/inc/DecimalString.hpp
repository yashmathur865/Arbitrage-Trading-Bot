#pragma once

// DecimalString.hpp — exact, allocation-free decimal <-> scaled-integer conversion.
//
// No floating point anywhere.  Every function is overflow-checked: a value that
// cannot be represented is reported, never wrapped.  Binance decimal strings
// are non-negative and carry at most 8 fractional digits, usually zero-padded
// ("0.01000000"); trailing zeros are therefore significant to the *format* but
// never to the *value*.

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace arbitrage::exchange {

// 10^18 is the largest power of ten that fits in int64_t.
inline constexpr int kMaxPowerOfTenExponent = 18;

[[nodiscard]] constexpr int64_t powerOfTen(int exponent) noexcept
{
    int64_t result = 1;
    for (int step = 0; step < exponent; ++step)
        result *= 10;
    return result;
}

// Returns log10(factor) when factor is an exact power of ten in [1, 10^18], else -1.
[[nodiscard]] constexpr int decimalPlacesOfFactor(int64_t factor) noexcept
{
    if (factor < 1)
        return -1;
    int places = 0;
    while (factor % 10 == 0)
    {
        factor /= 10;
        ++places;
    }
    return (factor == 1 && places <= kMaxPowerOfTenExponent) ? places : -1;
}

// ---------------------------------------------------------------------------
// Scaled parse: "50000.01" with factor 100 -> 5'000'001.
// ---------------------------------------------------------------------------

enum class DecimalParseStatus : uint8_t
{
    Ok,
    Malformed,   // empty, sign, stray characters, no digits, or factor not a power of ten
    Overflow,    // result does not fit in int64_t
};

enum class Rounding : uint8_t
{
    Down,   // drop digits beyond the scale (toward zero for non-negative values)
    Up,     // round any non-zero dropped digits up to the next unit
};

struct ScaledDecimal
{
    DecimalParseStatus status{ DecimalParseStatus::Malformed };
    int64_t            value{ 0 };
    // True when non-zero digits beyond the scale were dropped (or rounded up).
    // A price/quantity from the depth stream that is inexact means the exchange
    // is quoting finer than the engine's precision table: that is a rule change.
    bool               inexact{ false };

    [[nodiscard]] bool ok() const noexcept { return status == DecimalParseStatus::Ok; }
};

[[nodiscard]] inline ScaledDecimal parseScaledDecimal(
    std::string_view text,
    int64_t          factor,
    Rounding         rounding = Rounding::Down) noexcept
{
    ScaledDecimal result;

    const int places = decimalPlacesOfFactor(factor);
    if (places < 0 || text.empty())
        return result;

    std::size_t index          = 0;
    int64_t     integerPart    = 0;
    std::size_t integerDigits  = 0;

    while (index < text.size() && text[index] >= '0' && text[index] <= '9')
    {
        if (__builtin_mul_overflow(integerPart, int64_t{ 10 }, &integerPart) ||
            __builtin_add_overflow(integerPart, static_cast<int64_t>(text[index] - '0'), &integerPart))
        {
            result.status = DecimalParseStatus::Overflow;
            return result;
        }
        ++index;
        ++integerDigits;
    }

    int64_t     fraction       = 0;
    int         keptDigits     = 0;
    std::size_t fractionDigits = 0;
    bool        droppedNonZero = false;

    if (index < text.size() && text[index] == '.')
    {
        ++index;
        while (index < text.size() && text[index] >= '0' && text[index] <= '9')
        {
            const int digit = text[index] - '0';
            if (keptDigits < places)
            {
                fraction = fraction * 10 + digit;
                ++keptDigits;
            }
            else if (digit != 0)
            {
                droppedNonZero = true;
            }
            ++index;
            ++fractionDigits;
        }
    }

    if (index != text.size() || (integerDigits == 0 && fractionDigits == 0))
        return result;  // trailing garbage, or no digits at all

    // Right-pad the kept fractional digits up to the scale.
    for (; keptDigits < places; ++keptDigits)
        fraction *= 10;

    int64_t scaled = 0;
    if (__builtin_mul_overflow(integerPart, factor, &scaled) ||
        __builtin_add_overflow(scaled, fraction, &scaled))
    {
        result.status = DecimalParseStatus::Overflow;
        return result;
    }

    if (droppedNonZero && rounding == Rounding::Up &&
        __builtin_add_overflow(scaled, int64_t{ 1 }, &scaled))
    {
        result.status = DecimalParseStatus::Overflow;
        return result;
    }

    result.status  = DecimalParseStatus::Ok;
    result.value   = scaled;
    result.inexact = droppedNonZero;
    return result;
}

// ---------------------------------------------------------------------------
// Exact decimal: the value of a filter string, independent of its padding.
//   "0.00010000" -> { unscaled = 1,      decimals = 4 }
//   "922327.00000000" -> { unscaled = 922327, decimals = 0 }
// ---------------------------------------------------------------------------

struct ExactDecimal
{
    int64_t unscaled{ 0 };
    int     decimals{ 0 };   // fractional digits after trimming trailing zeros
};

[[nodiscard]] inline bool parseExactDecimal(std::string_view text, ExactDecimal& out) noexcept
{
    // Parse at the widest scale we support, then strip trailing zeros.
    constexpr int     kWorkingPlaces = 8;
    constexpr int64_t kWorkingFactor = 100'000'000LL;

    const ScaledDecimal parsed = parseScaledDecimal(text, kWorkingFactor, Rounding::Down);
    if (!parsed.ok() || parsed.inexact)
        return false;   // more than 8 decimals: not a Binance spot value

    int64_t unscaled = parsed.value;
    int     decimals = kWorkingPlaces;
    while (decimals > 0 && unscaled % 10 == 0)
    {
        unscaled /= 10;
        --decimals;
    }
    out.unscaled = unscaled;
    out.decimals = decimals;
    return true;
}

// Re-expresses an exact decimal at 10^targetDecimals.  Fails when the value is
// finer than the target scale (it cannot be represented exactly) or overflows.
[[nodiscard]] inline bool toScale(const ExactDecimal& value, int targetDecimals, int64_t& out) noexcept
{
    if (value.decimals > targetDecimals || targetDecimals > kMaxPowerOfTenExponent)
        return false;
    return !__builtin_mul_overflow(
        value.unscaled, powerOfTen(targetDecimals - value.decimals), &out);
}

// ---------------------------------------------------------------------------
// Scaled format: 123456 with factor 100000 -> "1.23456".
// Always emits exactly log10(factor) fractional digits so the string is a
// multiple of the step it was derived from.  Returns characters written
// (excluding the terminator), or 0 on invalid input / insufficient space.
// ---------------------------------------------------------------------------
[[nodiscard]] inline int formatScaledDecimal(
    int64_t     value,
    int64_t     factor,
    char*       buffer,
    std::size_t bufferSize) noexcept
{
    const int places = decimalPlacesOfFactor(factor);
    if (places < 0 || value < 0 || buffer == nullptr)
        return 0;

    char        digits[24];
    std::size_t length = 0;
    int64_t     remaining = value;

    // Collect at least places+1 digits so "0.00012" keeps its leading zero.
    while (remaining > 0 || length <= static_cast<std::size_t>(places))
    {
        digits[length++] = static_cast<char>('0' + remaining % 10);
        remaining /= 10;
    }

    const std::size_t outputLength = length + (places > 0 ? 1u : 0u);
    if (outputLength + 1u > bufferSize)
        return 0;

    std::size_t out = 0;
    for (std::size_t position = length; position > 0; --position)
    {
        if (places > 0 && position == static_cast<std::size_t>(places))
            buffer[out++] = '.';
        buffer[out++] = digits[position - 1];
    }
    buffer[out] = '\0';
    return static_cast<int>(out);
}

}  // namespace arbitrage::exchange
