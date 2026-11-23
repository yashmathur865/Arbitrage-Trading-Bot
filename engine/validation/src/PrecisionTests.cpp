#include <gtest/gtest.h>

#include "exchange/inc/DecimalString.hpp"
#include "exchange/inc/PrecisionTable.hpp"

#include <cstdint>
#include <cstring>
#include <string>

using namespace arbitrage::exchange;

// ---------------------------------------------------------------------------
// parseScaledDecimal
// ---------------------------------------------------------------------------

TEST(ScaledDecimal, PaddedAndTrimmedStringsGiveTheSameValue)
{
    // The old loader counted every fractional digit, so "0.01000000" gave 10^8.
    EXPECT_EQ(parseScaledDecimal("0.01000000", 100).value, 1);
    EXPECT_EQ(parseScaledDecimal("0.01",       100).value, 1);
    EXPECT_EQ(parseScaledDecimal("50000.01",   100).value, 5'000'001);
    EXPECT_EQ(parseScaledDecimal("50000.1",    100).value, 5'000'010);
    EXPECT_EQ(parseScaledDecimal("50000",      100).value, 5'000'000);
    EXPECT_FALSE(parseScaledDecimal("0.01000000", 100).inexact);
}

TEST(ScaledDecimal, EveryTickAndStepFromTheLiveExchangeIsExactAtItsScale)
{
    EXPECT_EQ(parseScaledDecimal("0.00001000", 100'000).value, 1);   // BTCUSDT step
    EXPECT_EQ(parseScaledDecimal("0.00010000", 10'000).value,  1);   // ETH step
    EXPECT_EQ(parseScaledDecimal("0.00001000", 1'000'000).value, 10);// ETHBTC tick at legacy scale
    EXPECT_EQ(parseScaledDecimal("9000.00000000", 10'000).value, 90'000'000);
}

TEST(ScaledDecimal, DroppedNonZeroDigitsAreReportedAsInexact)
{
    const ScaledDecimal truncated = parseScaledDecimal("0.00000100", 1'000'000);
    EXPECT_TRUE(truncated.ok());
    EXPECT_EQ(truncated.value, 1);
    EXPECT_FALSE(truncated.inexact);   // "00" beyond the scale are zeros

    const ScaledDecimal lossy = parseScaledDecimal("0.123456", 10'000);
    EXPECT_TRUE(lossy.ok());
    EXPECT_EQ(lossy.value, 1'234);
    EXPECT_TRUE(lossy.inexact);        // "56" were dropped
}

TEST(ScaledDecimal, RoundingUpAddsOneUnitOnlyWhenDigitsWereDropped)
{
    EXPECT_EQ(parseScaledDecimal("100.37123456", 100, Rounding::Down).value, 10'037);
    EXPECT_EQ(parseScaledDecimal("100.37123456", 100, Rounding::Up).value,   10'038);
    EXPECT_EQ(parseScaledDecimal("100.37000000", 100, Rounding::Up).value,   10'037);
}

TEST(ScaledDecimal, SmallBtcQuoteAmountIsNotTruncatedToZero)
{
    // ETHBTC quote amounts are BTC.  Parsed at the USDT scale (100) these became
    // 0, which made leg 3 request 0 lots.  At the BTC lot scale they are exact.
    EXPECT_EQ(parseScaledDecimal("0.00160000", 100).value,     0);
    EXPECT_EQ(parseScaledDecimal("0.00160000", 100'000).value, 160);
    EXPECT_EQ(parseScaledDecimal("0.05432100", 100'000).value, 5'432);
}

TEST(ScaledDecimal, MalformedInputIsRejectedNotReadAsZero)
{
    for (const char* bad : { "", "-1", "+1", "1.2.3", "abc", "1e5", "0x10", ".", " 1", "1 ", "1,5" })
        EXPECT_EQ(parseScaledDecimal(bad, 100).status, DecimalParseStatus::Malformed) << bad;

    EXPECT_EQ(parseScaledDecimal("1.0", 0).status,   DecimalParseStatus::Malformed);   // factor not a power of ten
    EXPECT_EQ(parseScaledDecimal("1.0", 250).status, DecimalParseStatus::Malformed);
    EXPECT_EQ(parseScaledDecimal("1.0", -10).status, DecimalParseStatus::Malformed);
}

TEST(ScaledDecimal, OverflowIsReportedNotWrapped)
{
    EXPECT_EQ(parseScaledDecimal("9223372036854775808", 1).status,        DecimalParseStatus::Overflow);
    EXPECT_EQ(parseScaledDecimal("99999999999999999", 100'000'000).status, DecimalParseStatus::Overflow);
    EXPECT_EQ(parseScaledDecimal("92233720368547758.07", 100).status,     DecimalParseStatus::Ok);
    EXPECT_EQ(parseScaledDecimal("92233720368547758.08", 100).status,     DecimalParseStatus::Overflow);
}

TEST(ScaledDecimal, FractionOnlyAndIntegerOnlyForms)
{
    EXPECT_EQ(parseScaledDecimal(".5", 100).value, 50);
    EXPECT_EQ(parseScaledDecimal("5.", 100).value, 500);
    EXPECT_EQ(parseScaledDecimal("0",  100).value, 0);
    EXPECT_EQ(parseScaledDecimal("0.00000000", 100'000).value, 0);
}

// ---------------------------------------------------------------------------
// decimalPlacesOfFactor
// ---------------------------------------------------------------------------

TEST(ScaledDecimal, PlacesOfFactorRecognisesOnlyPowersOfTen)
{
    EXPECT_EQ(decimalPlacesOfFactor(1), 0);
    EXPECT_EQ(decimalPlacesOfFactor(100), 2);
    EXPECT_EQ(decimalPlacesOfFactor(100'000'000), 8);
    EXPECT_EQ(decimalPlacesOfFactor(1'000'000'000'000'000'000LL), 18);
    EXPECT_EQ(decimalPlacesOfFactor(0), -1);
    EXPECT_EQ(decimalPlacesOfFactor(-100), -1);
    EXPECT_EQ(decimalPlacesOfFactor(250), -1);
    EXPECT_EQ(decimalPlacesOfFactor(20), -1);
}

// ---------------------------------------------------------------------------
// ExactDecimal / toScale
// ---------------------------------------------------------------------------

TEST(ExactDecimal, TrimsTrailingZerosToTheSignificantDecimals)
{
    ExactDecimal value;
    ASSERT_TRUE(parseExactDecimal("0.00010000", value));
    EXPECT_EQ(value.unscaled, 1);
    EXPECT_EQ(value.decimals, 4);

    ASSERT_TRUE(parseExactDecimal("0.00001000", value));
    EXPECT_EQ(value.unscaled, 1);
    EXPECT_EQ(value.decimals, 5);

    ASSERT_TRUE(parseExactDecimal("0.05000000", value));
    EXPECT_EQ(value.unscaled, 5);
    EXPECT_EQ(value.decimals, 2);

    ASSERT_TRUE(parseExactDecimal("922327.00000000", value));
    EXPECT_EQ(value.unscaled, 922'327);
    EXPECT_EQ(value.decimals, 0);

    ASSERT_TRUE(parseExactDecimal("0.00000000", value));
    EXPECT_EQ(value.unscaled, 0);
}

TEST(ExactDecimal, MoreThanEightDecimalsIsNotABinanceSpotValue)
{
    ExactDecimal value;
    EXPECT_FALSE(parseExactDecimal("0.000000001", value));
    EXPECT_FALSE(parseExactDecimal("", value));
    EXPECT_FALSE(parseExactDecimal("abc", value));
}

TEST(ExactDecimal, ToScaleRefusesToTruncate)
{
    ExactDecimal step;
    ASSERT_TRUE(parseExactDecimal("0.00010000", step));   // 1e-4

    int64_t units = 0;
    EXPECT_TRUE(toScale(step, 4, units));
    EXPECT_EQ(units, 1);
    EXPECT_TRUE(toScale(step, 6, units));
    EXPECT_EQ(units, 100);
    EXPECT_FALSE(toScale(step, 3, units));                // 1e-4 is finer than 1e-3
}

// ---------------------------------------------------------------------------
// formatScaledDecimal
// ---------------------------------------------------------------------------

namespace {
std::string fmt(int64_t value, int64_t factor)
{
    char buffer[40];
    const int written = formatScaledDecimal(value, factor, buffer, sizeof(buffer));
    return written > 0 ? std::string{ buffer, static_cast<std::size_t>(written) } : std::string{ "<fail>" };
}
}  // namespace

TEST(FormatScaledDecimal, EmitsExactlyTheScaleDigits)
{
    EXPECT_EQ(fmt(1, 100'000),      "0.00001");
    EXPECT_EQ(fmt(0, 100'000),      "0.00000");
    EXPECT_EQ(fmt(123'456, 100'000), "1.23456");
    EXPECT_EQ(fmt(10'000, 10'000),  "1.0000");
    EXPECT_EQ(fmt(15, 10),          "1.5");
    EXPECT_EQ(fmt(5, 1),            "5");
    EXPECT_EQ(fmt(0, 1),            "0");
    EXPECT_EQ(fmt(160, 100'000),    "0.00160");
    EXPECT_EQ(fmt(5'000'001, 100),  "50000.01");
}

TEST(FormatScaledDecimal, RejectsInvalidInputAndSmallBuffers)
{
    char buffer[4];
    EXPECT_EQ(formatScaledDecimal(1, 100'000, buffer, sizeof(buffer)), 0);   // does not fit
    char big[32];
    EXPECT_EQ(formatScaledDecimal(-1, 100, big, sizeof(big)), 0);            // negative
    EXPECT_EQ(formatScaledDecimal(1, 250, big, sizeof(big)), 0);             // not a power of ten
    EXPECT_EQ(formatScaledDecimal(1, 100, nullptr, 10), 0);
}

TEST(FormatScaledDecimal, RoundTripsThroughTheParserForEveryScale)
{
    const int64_t factors[] = { 1, 10, 100, 10'000, 100'000, 1'000'000, 100'000'000 };
    const int64_t values[]  = { 0, 1, 9, 10, 99, 100, 12'345, 99'999'999, 5'000'001'234LL };
    for (const int64_t factor : factors)
    {
        for (const int64_t value : values)
        {
            const std::string text = fmt(value, factor);
            ASSERT_NE(text, "<fail>") << value << " @ " << factor;
            const ScaledDecimal parsed = parseScaledDecimal(text, factor);
            ASSERT_TRUE(parsed.ok()) << text;
            EXPECT_EQ(parsed.value, value) << text << " @ " << factor;
            EXPECT_FALSE(parsed.inexact) << text;
        }
    }
}

// ---------------------------------------------------------------------------
// PrecisionTable
// ---------------------------------------------------------------------------

TEST(PrecisionTable, DefaultsEqualTheLegacyConstants)
{
    const PrecisionTable& table = precision();
    EXPECT_EQ(table.usdt,        100);
    EXPECT_EQ(table.ethBtcPrice, 1'000'000);
    EXPECT_EQ(table.ethLot,      10'000);
    EXPECT_EQ(table.btcLot,      100'000);
}

TEST(PrecisionTable, PerSymbolAccessorsFollowTheModel)
{
    const PrecisionTable table{ 1'000, 10'000'000, 100'000, 1'000'000 };
    EXPECT_EQ(table.priceFactor(SymbolId::BtcUsdt),    1'000);
    EXPECT_EQ(table.priceFactor(SymbolId::EthUsdt),    1'000);
    EXPECT_EQ(table.priceFactor(SymbolId::EthBtc),     10'000'000);
    EXPECT_EQ(table.quantityFactor(SymbolId::BtcUsdt), 1'000'000);
    EXPECT_EQ(table.quantityFactor(SymbolId::EthUsdt), 100'000);
    EXPECT_EQ(table.quantityFactor(SymbolId::EthBtc),  100'000);
    // The quote of ETHBTC is BTC, held at the fixed exact 1e-8 amount scale (money, not a lot size).
    EXPECT_EQ(table.quoteFactor(SymbolId::BtcUsdt),    1'000);
    EXPECT_EQ(table.quoteFactor(SymbolId::EthUsdt),    1'000);
    EXPECT_EQ(table.quoteFactor(SymbolId::EthBtc),     kBtcAmountScale);
    EXPECT_EQ(kBtcAmountScale, 100'000'000);
    EXPECT_EQ(table.priceFactor(SymbolId::Count),      0);
}

TEST(PrecisionTable, ValidityRequiresPowersOfTenUpToEightDecimals)
{
    EXPECT_TRUE(PrecisionTable{}.isValid());
    EXPECT_TRUE((PrecisionTable{ 100'000'000, 100'000'000, 100'000'000, 100'000'000 }.isValid()));
    EXPECT_FALSE((PrecisionTable{ 1'000'000'000, 1, 1, 1 }.isValid()));   // > 8 decimals
    EXPECT_FALSE((PrecisionTable{ 100, 250, 1, 1 }.isValid()));           // not a power of ten
    EXPECT_FALSE((PrecisionTable{ 0, 1, 1, 1 }.isValid()));
    EXPECT_FALSE((PrecisionTable{ 100, 1, -10, 1 }.isValid()));
}

TEST(PrecisionTable, ScopedPrecisionSwapsAndRestores)
{
    const PrecisionTable fine{ 1'000, 10'000'000, 100'000, 1'000'000 };
    {
        test_support::ScopedPrecision scope{ fine };
        EXPECT_EQ(precision().usdt, 1'000);
        {
            test_support::ScopedPrecision inner{ PrecisionTable{ 10, 10, 10, 10 } };
            EXPECT_EQ(precision().usdt, 10);
        }
        EXPECT_EQ(precision().usdt, 1'000);
    }
    EXPECT_EQ(precision().usdt, 100);
}

TEST(PrecisionTable, InstallIsOncePerProcessAndRejectsDifferentTables)
{
    EXPECT_FALSE(installPrecision(PrecisionTable{ 250, 1, 1, 1 }));     // invalid never installs
    EXPECT_TRUE(installPrecision(kLegacyPrecision));
    EXPECT_TRUE(isPrecisionInstalled());
    EXPECT_TRUE(installPrecision(kLegacyPrecision));                    // equal table: idempotent
    EXPECT_FALSE(installPrecision(PrecisionTable{ 1'000, 1'000'000, 10'000, 100'000 }));
    EXPECT_EQ(precision().usdt, 100);                                   // unchanged
}
