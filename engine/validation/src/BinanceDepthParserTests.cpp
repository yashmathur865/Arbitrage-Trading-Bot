#include <gtest/gtest.h>

#include "exchange/inc/BinanceTypes.hpp"
#include "exchange/inc/BinanceDepthParser.hpp"

#include <chrono>
#include <cstring>
#include <string>

// BinanceDepthParserTests.cpp — validates DepthUpdate struct layout, the
// decimal-string→ticks converter, and the full JSON frame parser.
//
// All tests are offline (no network).  The parser is fed hand-crafted JSON
// strings that match the exact format Binance sends over the combined stream.

using arbitrage::exchange::BinanceDepthParser;
using arbitrage::exchange::DepthUpdate;
using arbitrage::exchange::ParseResult;
using arbitrage::exchange::SymbolId;
using arbitrage::exchange::decimalStringToTicks;

// ---------------------------------------------------------------------------
// Phase 1.4 — DepthUpdate struct layout
// ---------------------------------------------------------------------------

TEST(BinanceTypes, DepthUpdateIsTriviallyCopyable)
{
    EXPECT_TRUE(std::is_trivially_copyable_v<DepthUpdate>);
}

TEST(BinanceTypes, DepthUpdateSizeFitsWithinBudget)
{
    // The element is copied through the ring on every update, so its size is a
    // budget: header (48 bytes) + two sides of kMaxPriceLevelsPerUpdate levels.
    EXPECT_EQ(sizeof(DepthUpdate),
              48u + 2u * arbitrage::exchange::kMaxPriceLevelsPerUpdate *
                        sizeof(arbitrage::exchange::PriceLevel));
    EXPECT_LE(sizeof(DepthUpdate), 4352u)
        << "sizeof(DepthUpdate) = " << sizeof(DepthUpdate);
}

TEST(BinanceTypes, ZeroInitialisedUpdateIsADelta)
{
    // Replay and simulation build updates by value-initialisation; they must
    // keep meaning "delta".
    DepthUpdate update{};
    EXPECT_EQ(update.kind, arbitrage::exchange::DepthUpdateKind::Delta);
}

TEST(BinanceTypes, PriceLevelIsTriviallyCopyable)
{
    EXPECT_TRUE(std::is_trivially_copyable_v<arbitrage::exchange::PriceLevel>);
}

// ---------------------------------------------------------------------------
// Phase 1.5 — decimalStringToTicks
// ---------------------------------------------------------------------------

TEST(DecimalStringToTicks, BasicTwoDecimalPlaces)
{
    // "50000.01" × 100 = 5000001
    EXPECT_EQ(decimalStringToTicks("50000.01", 100LL), 5'000'001LL);
}

TEST(DecimalStringToTicks, TrailingZeroOmission)
{
    // "50000.1" × 100 = 5000010  (NOT 500001 — missing trailing zero is right-padded)
    EXPECT_EQ(decimalStringToTicks("50000.1", 100LL), 5'000'010LL);
}

TEST(DecimalStringToTicks, FractionalPartTruncation)
{
    // "0.00000100" × 1000000 = 1  (8 frac digits, 6 required → divide by 100)
    EXPECT_EQ(decimalStringToTicks("0.00000100", 1'000'000LL), 1LL);
}

TEST(DecimalStringToTicks, NoFractionalPart)
{
    // "50000" × 100 = 5000000
    EXPECT_EQ(decimalStringToTicks("50000", 100LL), 5'000'000LL);
}

TEST(DecimalStringToTicks, ZeroQuantity)
{
    // "0.00000000" × 100000 = 0  (delete-level sentinel)
    EXPECT_EQ(decimalStringToTicks("0.00000000", 100'000LL), 0LL);
}

TEST(DecimalStringToTicks, EthBtcPrice)
{
    // "0.065432" × 1000000 = 65432
    EXPECT_EQ(decimalStringToTicks("0.065432", 1'000'000LL), 65'432LL);
}

TEST(DecimalStringToTicks, EthUsdtQuantity)
{
    // "0.1000" × 10000 = 1000
    EXPECT_EQ(decimalStringToTicks("0.1000", 10'000LL), 1'000LL);
}

TEST(DecimalStringToTicks, ExactPrecisionMatch)
{
    // "1.50000" × 100000 = 150000  (5 fractional digits, 5 required)
    EXPECT_EQ(decimalStringToTicks("1.50000", 100'000LL), 150'000LL);
}

TEST(DecimalStringToTicks, IntegerOnly)
{
    // "100" × 1000000 = 100000000
    EXPECT_EQ(decimalStringToTicks("100", 1'000'000LL), 100'000'000LL);
}

TEST(DecimalStringToTicks, EmptyStringReturnsZero)
{
    EXPECT_EQ(decimalStringToTicks("", 100LL), 0LL);
}

TEST(DecimalStringToTicks, MalformedStringReturnsZero)
{
    EXPECT_EQ(decimalStringToTicks("abc.def", 100LL), 0LL);
}

// ---------------------------------------------------------------------------
// Phase 1.5 — BinanceDepthParser::parseFrame
// ---------------------------------------------------------------------------

// Canonical Binance combined-stream depth update for BTCUSDT.
// priceFactor=100, quantityFactor=100000.
static constexpr std::string_view kBtcUsdtFrame =
    R"({"stream":"btcusdt@depth@100ms","data":{"e":"depthUpdate","E":1753286400000,"s":"BTCUSDT","U":1000000,"u":1000010,"b":[["50000.01","1.50000"],["49999.99","0.25000"]],"a":[["50001.00","0.75000"],["50002.00","2.00000"]]}})";

static constexpr std::string_view kEthUsdtFrame =
    R"({"stream":"ethusdt@depth@100ms","data":{"e":"depthUpdate","E":1753286400001,"s":"ETHUSDT","U":2000000,"u":2000005,"b":[["3000.01","10.0000"]],"a":[["3001.00","5.0000"]]}})";

static constexpr std::string_view kEthBtcFrame =
    R"({"stream":"ethbtc@depth@100ms","data":{"e":"depthUpdate","E":1753286400002,"s":"ETHBTC","U":3000000,"u":3000002,"b":[["0.065432","8.0000"]],"a":[["0.065500","3.0000"]]}})";

// Helper: wrap a string_view as a uint8_t span.
static std::span<const uint8_t> asBytes(std::string_view stringView) noexcept
{
    return { reinterpret_cast<const uint8_t*>(stringView.data()), stringView.size() };
}

// ---------------------------------------------------------------------------

TEST(BinanceDepthParser, ParseBtcUsdtFrameSucceeds)
{
    BinanceDepthParser parser;
    DepthUpdate update{};

    const ParseResult result = parser.parseFrame(asBytes(kBtcUsdtFrame), update);

    ASSERT_EQ(result, ParseResult::Success)
        << parseResultToString(result);

    EXPECT_EQ(update.symbolId,         SymbolId::BtcUsdt);
    EXPECT_EQ(update.eventTimestampMs, 1753286400000LL);
    EXPECT_EQ(update.firstUpdateId,    1000000u);
    EXPECT_EQ(update.finalUpdateId,    1000010u);

    ASSERT_EQ(update.bidLevelCount, 2u);
    EXPECT_EQ(update.bidLevels[0].priceTicks,   5'000'001LL);  // "50000.01" × 100
    EXPECT_EQ(update.bidLevels[0].quantityLots,   150'000LL);  // "1.50000"  × 100000
    EXPECT_EQ(update.bidLevels[1].priceTicks,   4'999'999LL);  // "49999.99" × 100
    EXPECT_EQ(update.bidLevels[1].quantityLots,    25'000LL);  // "0.25000"  × 100000

    ASSERT_EQ(update.askLevelCount, 2u);
    EXPECT_EQ(update.askLevels[0].priceTicks,   5'000'100LL);  // "50001.00" × 100
    EXPECT_EQ(update.askLevels[0].quantityLots,    75'000LL);  // "0.75000"  × 100000
    EXPECT_EQ(update.askLevels[1].priceTicks,   5'000'200LL);  // "50002.00" × 100
    EXPECT_EQ(update.askLevels[1].quantityLots,   200'000LL);  // "2.00000"  × 100000
}

TEST(BinanceDepthParser, ParseEthUsdtFrameUsesCorrectPrecision)
{
    BinanceDepthParser parser;
    DepthUpdate update{};

    ASSERT_EQ(parser.parseFrame(asBytes(kEthUsdtFrame), update), ParseResult::Success);

    EXPECT_EQ(update.symbolId, SymbolId::EthUsdt);
    ASSERT_EQ(update.bidLevelCount, 1u);
    EXPECT_EQ(update.bidLevels[0].priceTicks,   300'001LL);  // "3000.01" × 100
    EXPECT_EQ(update.bidLevels[0].quantityLots, 100'000LL);  // "10.0000" × 10000
}

TEST(BinanceDepthParser, ParseEthBtcFrameUsesCorrectPrecision)
{
    BinanceDepthParser parser;
    DepthUpdate update{};

    ASSERT_EQ(parser.parseFrame(asBytes(kEthBtcFrame), update), ParseResult::Success);

    EXPECT_EQ(update.symbolId, SymbolId::EthBtc);
    ASSERT_EQ(update.bidLevelCount, 1u);
    EXPECT_EQ(update.bidLevels[0].priceTicks,  65'432LL);  // "0.065432" × 1000000
    EXPECT_EQ(update.bidLevels[0].quantityLots, 80'000LL);  // "8.0000"   × 10000
}

TEST(BinanceDepthParser, MalformedJsonReturnsInvalidJson)
{
    BinanceDepthParser parser;
    DepthUpdate update{};

    const std::string notJson = "this is not json at all";
    const ParseResult result  = parser.parseFrame(asBytes(notJson), update);

    EXPECT_EQ(result, ParseResult::InvalidJson)
        << "Malformed input must return InvalidJson";
}

TEST(BinanceDepthParser, UnknownSymbolReturnsUnknownSymbol)
{
    BinanceDepthParser parser;
    DepthUpdate update{};

    const std::string unknownStream =
        R"({"stream":"solusdt@depth@100ms","data":{"e":"depthUpdate","E":1,"s":"SOLUSDT","U":1,"u":2,"b":[],"a":[]}})";

    const ParseResult result = parser.parseFrame(asBytes(unknownStream), update);

    EXPECT_EQ(result, ParseResult::UnknownSymbol);
}

TEST(BinanceDepthParser, EmptyBidsAndAsksArraysAreValid)
{
    BinanceDepthParser parser;
    DepthUpdate update{};

    const std::string emptyLevels =
        R"({"stream":"btcusdt@depth@100ms","data":{"e":"depthUpdate","E":1753286400000,"s":"BTCUSDT","U":100,"u":100,"b":[],"a":[]}})";

    ASSERT_EQ(parser.parseFrame(asBytes(emptyLevels), update), ParseResult::Success);
    EXPECT_EQ(update.bidLevelCount, 0u);
    EXPECT_EQ(update.askLevelCount, 0u);
}

TEST(BinanceDepthParser, ParseResultToStringCoversAllEnumerators)
{
    const ParseResult results[] = {
        ParseResult::Success,
        ParseResult::InvalidJson,
        ParseResult::UnknownSymbol,
        ParseResult::UnexpectedFormat,
        ParseResult::LevelsTruncated,
        ParseResult::PrecisionLoss,
    };
    for (const ParseResult result : results)
    {
        const char* label = parseResultToString(result);
        EXPECT_NE(label, nullptr);
        EXPECT_GT(std::strlen(label), 0u);
    }
}

TEST(BinanceDepthParser, ParserIsReusableAcrossMultipleCalls)
{
    // The same parser instance must handle successive frames correctly —
    // simdjson ondemand reuses internal scratch buffers.
    BinanceDepthParser parser;
    DepthUpdate update{};

    ASSERT_EQ(parser.parseFrame(asBytes(kBtcUsdtFrame), update), ParseResult::Success);
    EXPECT_EQ(update.symbolId, SymbolId::BtcUsdt);

    ASSERT_EQ(parser.parseFrame(asBytes(kEthUsdtFrame), update), ParseResult::Success);
    EXPECT_EQ(update.symbolId, SymbolId::EthUsdt);

    ASSERT_EQ(parser.parseFrame(asBytes(kEthBtcFrame), update), ParseResult::Success);
    EXPECT_EQ(update.symbolId, SymbolId::EthBtc);
}

TEST(BinanceDepthParser, RepeatedParsesProduceConsistentResults)
{
    // Regression guard: verify simdjson handles sustained repeated parsing without
    // accumulating state, crashing, or corrupting results.
    // Wall-clock performance is validated by the live ingest_validation binary
    // using rdtsc histograms — not by a wall-clock threshold here.
    BinanceDepthParser parser;
    DepthUpdate firstUpdate{};
    ASSERT_EQ(parser.parseFrame(asBytes(kBtcUsdtFrame), firstUpdate), ParseResult::Success);

    constexpr std::size_t kIterationCount = 10'000u;
    for (std::size_t iterationIndex = 0u; iterationIndex < kIterationCount; ++iterationIndex)
    {
        DepthUpdate update{};
        ASSERT_EQ(parser.parseFrame(asBytes(kBtcUsdtFrame), update), ParseResult::Success);
        // Every parse of the same frame must produce identical results.
        ASSERT_EQ(update.symbolId,       firstUpdate.symbolId);
        ASSERT_EQ(update.bidLevelCount,  firstUpdate.bidLevelCount);
        ASSERT_EQ(update.askLevelCount,  firstUpdate.askLevelCount);
        ASSERT_EQ(update.finalUpdateId,  firstUpdate.finalUpdateId);
    }
}
