#include "exchange/inc/BinanceDepthParser.hpp"

#include <cstring>

namespace arbitrage::exchange {

// ---------------------------------------------------------------------------
// Compile-time power-of-10 lookup table.
// Used by decimalStringToTicks to replace the padding/truncation loops.
// Index is the number of decimal places (0 = factor 1, 6 = factor 1,000,000).
// ---------------------------------------------------------------------------
namespace {

constexpr int64_t kPowersOfTen[] = {
    1LL,
    10LL,
    100LL,
    1'000LL,
    10'000LL,
    100'000LL,
    1'000'000LL,
    10'000'000LL,
    100'000'000LL,
};
constexpr std::size_t kMaxPowerOfTenIndex =
    sizeof(kPowersOfTen) / sizeof(kPowersOfTen[0]) - 1u;

}  // namespace

// ---------------------------------------------------------------------------
// parseResultToString
// ---------------------------------------------------------------------------

const char* parseResultToString(ParseResult result) noexcept
{
    switch (result)
    {
        case ParseResult::Success:           return "Success";
        case ParseResult::InvalidJson:       return "InvalidJson";
        case ParseResult::UnknownSymbol:     return "UnknownSymbol";
        case ParseResult::UnexpectedFormat:  return "UnexpectedFormat";
        case ParseResult::LevelsTruncated:   return "LevelsTruncated";
    }
    return "UnknownParseResult";
}

// ---------------------------------------------------------------------------
// decimalStringToTicks
//
// Algorithm (no floating-point):
//   1. Split string at '.'.
//   2. Parse integer part as int64_t.
//   3. Parse fractional digits as int64_t.
//   4. Compute requiredDecimalPlaces = log10(precisionFactor).
//   5. If fractionalDigits < required: right-pad by multiplying by 10^(diff).
//      If fractionalDigits > required: right-truncate by dividing by 10^(diff).
//   6. result = integerPart * precisionFactor + adjustedFractionalPart.
// ---------------------------------------------------------------------------

[[nodiscard]] int64_t decimalStringToTicks(std::string_view decimalString,
                                           int64_t          precisionFactor) noexcept
{
    if (decimalString.empty() || precisionFactor <= 0)
        return 0;

    // -----------------------------------------------------------------------
    // 1. Locate the decimal point.
    // -----------------------------------------------------------------------
    std::size_t dotPosition = decimalString.size();  // sentinel: no dot
    for (std::size_t charIndex = 0u; charIndex < decimalString.size(); ++charIndex)
    {
        if (decimalString[charIndex] == '.')
        {
            dotPosition = charIndex;
            break;
        }
    }

    // -----------------------------------------------------------------------
    // 2. Parse the integer part.
    // -----------------------------------------------------------------------
    int64_t integerPart = 0;
    for (std::size_t charIndex = 0u; charIndex < dotPosition; ++charIndex)
    {
        const char digit = decimalString[charIndex];
        if (digit < '0' || digit > '9')
            return 0;  // malformed
        integerPart = integerPart * 10 + (digit - '0');
    }

    // -----------------------------------------------------------------------
    // 3. Compute required decimal places from precisionFactor using the
    //    lookup table (avoids a division loop on every price/qty parse).
    // -----------------------------------------------------------------------
    int64_t requiredDecimalPlaces = 0;
    {
        for (std::size_t tableIndex = 0u; tableIndex <= kMaxPowerOfTenIndex; ++tableIndex)
        {
            if (kPowersOfTen[tableIndex] == precisionFactor)
            {
                requiredDecimalPlaces = static_cast<int64_t>(tableIndex);
                break;
            }
        }
    }

    // -----------------------------------------------------------------------
    // 4. Parse the fractional part (if the dot was present).
    // -----------------------------------------------------------------------
    int64_t fractionalPart        = 0;
    int64_t actualDecimalPlaces   = 0;

    if (dotPosition < decimalString.size())
    {
        const std::string_view fractionalDigits =
            decimalString.substr(dotPosition + 1u);

        actualDecimalPlaces = static_cast<int64_t>(fractionalDigits.size());

        for (char digit : fractionalDigits)
        {
            if (digit < '0' || digit > '9')
                return 0;  // malformed
            fractionalPart = fractionalPart * 10 + (digit - '0');
        }

        // -------------------------------------------------------------------
        // 5. Align fractional part to the required precision.
        // -------------------------------------------------------------------
        const int64_t placeDifference = actualDecimalPlaces - requiredDecimalPlaces;

        if (placeDifference < 0)
        {
            // Fewer digits than required: right-pad (multiply by 10^|diff|).
            // e.g. "50000.1" × 100 → fracPart=1, diff=-1 → 1 × 10 = 10.
            const std::size_t paddingIndex =
                static_cast<std::size_t>(-placeDifference);
            if (paddingIndex <= kMaxPowerOfTenIndex)
                fractionalPart *= kPowersOfTen[paddingIndex];
            // else: extreme mismatch — fractionalPart stays as-is (truncated)
        }
        else if (placeDifference > 0)
        {
            // More digits than required: right-truncate (divide by 10^diff).
            // e.g. "0.00000100" × 1000000 → fracPart=100, diff=2 → 100 / 100 = 1.
            const std::size_t truncationIndex =
                static_cast<std::size_t>(placeDifference);
            if (truncationIndex <= kMaxPowerOfTenIndex)
                fractionalPart /= kPowersOfTen[truncationIndex];
            else
                fractionalPart = 0;  // too many extra digits — truncate to zero
        }
    }

    return integerPart * precisionFactor + fractionalPart;
}

// ---------------------------------------------------------------------------
// BinanceDepthParser::parseFrame
// ---------------------------------------------------------------------------

namespace {

// Resolve SymbolId and precision factors from the "stream" field value.
// Returns false if the symbol is not recognised.
[[nodiscard]] bool resolveSymbol(
    std::string_view streamName,
    SymbolId&        symbolId,
    int64_t&         pricePrecisionFactor,
    int64_t&         quantityPrecisionFactor) noexcept
{
    if (streamName.size() >= 8u &&
        streamName[0]=='b' && streamName[1]=='t' && streamName[2]=='c' &&
        streamName[3]=='u' && streamName[4]=='s' && streamName[5]=='d' &&
        streamName[6]=='t' && streamName[7]=='@')
    {
        symbolId               = SymbolId::BtcUsdt;
        pricePrecisionFactor    = kPriceFactor_BtcUsdt;
        quantityPrecisionFactor = kQuantityFactor_BtcUsdt;
        return true;
    }
    if (streamName.size() >= 8u &&
        streamName[0]=='e' && streamName[1]=='t' && streamName[2]=='h' &&
        streamName[3]=='u' && streamName[4]=='s' && streamName[5]=='d' &&
        streamName[6]=='t' && streamName[7]=='@')
    {
        symbolId               = SymbolId::EthUsdt;
        pricePrecisionFactor    = kPriceFactor_EthUsdt;
        quantityPrecisionFactor = kQuantityFactor_EthUsdt;
        return true;
    }
    if (streamName.size() >= 7u &&
        streamName[0]=='e' && streamName[1]=='t' && streamName[2]=='h' &&
        streamName[3]=='b' && streamName[4]=='t' && streamName[5]=='c' &&
        streamName[6]=='@')
    {
        symbolId               = SymbolId::EthBtc;
        pricePrecisionFactor    = kPriceFactor_EthBtc;
        quantityPrecisionFactor = kQuantityFactor_EthBtc;
        return true;
    }
    return false;
}

}  // namespace

ParseResult BinanceDepthParser::parseFrame(
    std::span<const uint8_t> sourceBytes,
    DepthUpdate&             destinationUpdate) noexcept
{
    // -----------------------------------------------------------------------
    // Guard: enforce maximum frame size.
    // -----------------------------------------------------------------------
    if (sourceBytes.empty() || sourceBytes.size() > kMaxJsonFrameSize)
        return ParseResult::UnexpectedFormat;

    // -----------------------------------------------------------------------
    // Copy into the padded internal buffer.
    // simdjson ondemand requires at least SIMDJSON_PADDING bytes of padding
    // after the last byte of JSON so its SIMD reads never go out of bounds.
    // Using a class-member buffer avoids heap allocation per call.
    // -----------------------------------------------------------------------
    std::memcpy(paddedJsonBuffer_, sourceBytes.data(), sourceBytes.size());
    std::memset(paddedJsonBuffer_ + sourceBytes.size(), 0, kSimdjsonPaddingBytes);

    static_assert(kSimdjsonPaddingBytes >= simdjson::SIMDJSON_PADDING,
        "kSimdjsonPaddingBytes must be >= simdjson::SIMDJSON_PADDING");

    // -----------------------------------------------------------------------
    // Parse the JSON document (reuses parser_'s internal scratch space).
    // -----------------------------------------------------------------------
    simdjson::ondemand::document doc;
    if (parser_.iterate(
            paddedJsonBuffer_,
            sourceBytes.size(),
            sourceBytes.size() + kSimdjsonPaddingBytes
        ).get(doc) != simdjson::SUCCESS)
        return ParseResult::InvalidJson;

    // Force upfront type check: the root must be a JSON object.
    // This catches documents that are valid JSON scalars/arrays (or non-JSON
    // garbage that simdjson accepts lazily) before we try to access fields.
    simdjson::ondemand::object rootObject;
    if (doc.get_object().get(rootObject) != simdjson::SUCCESS)
        return ParseResult::InvalidJson;

    // -----------------------------------------------------------------------
    // Extract "stream" field to resolve symbol and precision factors.
    // Combined stream format: {"stream":"btcusdt@depth@100ms","data":{...}}
    // -----------------------------------------------------------------------
    std::string_view streamName;
    if (rootObject["stream"].get(streamName) != simdjson::SUCCESS)
        return ParseResult::UnexpectedFormat;

    SymbolId symbolId;
    int64_t  pricePrecisionFactor;
    int64_t  quantityPrecisionFactor;

    if (!resolveSymbol(streamName, symbolId, pricePrecisionFactor, quantityPrecisionFactor))
        return ParseResult::UnknownSymbol;

    // -----------------------------------------------------------------------
    // Descend into the "data" sub-object.
    // -----------------------------------------------------------------------
    simdjson::ondemand::object dataObject;
    if (rootObject["data"].get(dataObject) != simdjson::SUCCESS)
        return ParseResult::UnexpectedFormat;

    // Skip "e" (event type, always "depthUpdate" for our subscription).
    // Skip "s" (symbol string, already resolved from stream name).
    // Access in document order for maximum simdjson ondemand efficiency.

    int64_t eventTimestampMs = 0;
    if (dataObject["E"].get(eventTimestampMs) != simdjson::SUCCESS)
        return ParseResult::UnexpectedFormat;

    uint64_t firstUpdateId = 0u;
    if (dataObject["U"].get(firstUpdateId) != simdjson::SUCCESS)
        return ParseResult::UnexpectedFormat;

    uint64_t finalUpdateId = 0u;
    if (dataObject["u"].get(finalUpdateId) != simdjson::SUCCESS)
        return ParseResult::UnexpectedFormat;

    // -----------------------------------------------------------------------
    // Parse bids array ("b"): each element is ["price_str", "qty_str"].
    // -----------------------------------------------------------------------
    simdjson::ondemand::array bidsArray;
    if (dataObject["b"].get(bidsArray) != simdjson::SUCCESS)
        return ParseResult::UnexpectedFormat;

    uint32_t bidLevelCount  = 0u;
    bool     bidsTruncated  = false;

    for (auto levelResult : bidsArray)
    {
        if (bidLevelCount >= kMaxPriceLevelsPerUpdate)
        {
            bidsTruncated = true;
            break;
        }

        simdjson::ondemand::array levelArray;
        if (levelResult.get_array().get(levelArray) != simdjson::SUCCESS)
            return ParseResult::UnexpectedFormat;

        std::string_view priceString;
        std::string_view quantityString;
        int elementIndex = 0;

        for (auto elementResult : levelArray)
        {
            std::string_view elementString;
            if (elementResult.get_string().get(elementString) != simdjson::SUCCESS)
                return ParseResult::UnexpectedFormat;

            if (elementIndex == 0)       priceString    = elementString;
            else if (elementIndex == 1)  quantityString = elementString;
            ++elementIndex;
        }

        if (elementIndex < 2)
            return ParseResult::UnexpectedFormat;

        PriceLevel& level        = destinationUpdate.bidLevels[bidLevelCount++];
        level.priceTicks         = decimalStringToTicks(priceString,    pricePrecisionFactor);
        level.quantityLots       = decimalStringToTicks(quantityString, quantityPrecisionFactor);
    }

    // -----------------------------------------------------------------------
    // Parse asks array ("a"): same structure as bids.
    // -----------------------------------------------------------------------
    simdjson::ondemand::array asksArray;
    if (dataObject["a"].get(asksArray) != simdjson::SUCCESS)
        return ParseResult::UnexpectedFormat;

    uint32_t askLevelCount = 0u;
    bool     asksTruncated = false;

    for (auto levelResult : asksArray)
    {
        if (askLevelCount >= kMaxPriceLevelsPerUpdate)
        {
            asksTruncated = true;
            break;
        }

        simdjson::ondemand::array levelArray;
        if (levelResult.get_array().get(levelArray) != simdjson::SUCCESS)
            return ParseResult::UnexpectedFormat;

        std::string_view priceString;
        std::string_view quantityString;
        int elementIndex = 0;

        for (auto elementResult : levelArray)
        {
            std::string_view elementString;
            if (elementResult.get_string().get(elementString) != simdjson::SUCCESS)
                return ParseResult::UnexpectedFormat;

            if (elementIndex == 0)       priceString    = elementString;
            else if (elementIndex == 1)  quantityString = elementString;
            ++elementIndex;
        }

        if (elementIndex < 2)
            return ParseResult::UnexpectedFormat;

        PriceLevel& level  = destinationUpdate.askLevels[askLevelCount++];
        level.priceTicks   = decimalStringToTicks(priceString,    pricePrecisionFactor);
        level.quantityLots = decimalStringToTicks(quantityString, quantityPrecisionFactor);
    }

    // -----------------------------------------------------------------------
    // Populate the output struct (isSynchronized and receiveTimestampTicks
    // are set by BinanceBookSynchronizer and IoThread respectively).
    // -----------------------------------------------------------------------
    destinationUpdate.symbolId            = symbolId;
    destinationUpdate.eventTimestampMs    = eventTimestampMs;
    destinationUpdate.firstUpdateId       = firstUpdateId;
    destinationUpdate.finalUpdateId       = finalUpdateId;
    destinationUpdate.bidLevelCount       = bidLevelCount;
    destinationUpdate.askLevelCount       = askLevelCount;
    destinationUpdate.isSynchronized      = 0u;
    destinationUpdate.receiveTimestampTicks = 0u;

    if (bidsTruncated || asksTruncated)
        return ParseResult::LevelsTruncated;

    return ParseResult::Success;
}

}  // namespace arbitrage::exchange
