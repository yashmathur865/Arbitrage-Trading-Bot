#include "exchange/inc/BinanceDepthParser.hpp"

#include "exchange/inc/DecimalString.hpp"
#include "exchange/inc/PrecisionTable.hpp"

#include <cstring>

namespace arbitrage::exchange {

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
        case ParseResult::PrecisionLoss:     return "PrecisionLoss";
    }
    return "UnknownParseResult";
}

// ---------------------------------------------------------------------------
// decimalStringToTicks — compatibility wrapper over parseScaledDecimal.
// Returns 0 on any malformed or overflowing input; digits beyond the scale are
// truncated.  Hot-path code uses parseScaledDecimal directly so it can tell
// truncation apart from an exact value.
// ---------------------------------------------------------------------------

[[nodiscard]] int64_t decimalStringToTicks(std::string_view decimalString,
                                           int64_t          precisionFactor) noexcept
{
    const ScaledDecimal parsed = parseScaledDecimal(decimalString, precisionFactor);
    return parsed.ok() ? parsed.value : 0;
}

// ---------------------------------------------------------------------------
// BinanceDepthParser::parseFrame
// ---------------------------------------------------------------------------

namespace {

// Resolve SymbolId from the "stream" field value.  The scales come from the
// installed PrecisionTable, never from constants.
[[nodiscard]] bool resolveSymbol(std::string_view streamName, SymbolId& symbolId) noexcept
{
    const auto startsWith = [&](std::string_view prefix) noexcept {
        return streamName.size() >= prefix.size() &&
               streamName.compare(0, prefix.size(), prefix) == 0;
    };

    if (startsWith("btcusdt@")) { symbolId = SymbolId::BtcUsdt; return true; }
    if (startsWith("ethusdt@")) { symbolId = SymbolId::EthUsdt; return true; }
    if (startsWith("ethbtc@"))  { symbolId = SymbolId::EthBtc;  return true; }
    return false;
}

// Converts one ["price","qty"] pair.  An inexact value is not rounded away:
// the exchange is quoting finer than our scale, so the engine's assumptions
// about this symbol no longer hold.
[[nodiscard]] ParseResult convertLevel(
    std::string_view priceString,
    std::string_view quantityString,
    int64_t          priceFactor,
    int64_t          quantityFactor,
    PriceLevel&      level) noexcept
{
    const ScaledDecimal price    = parseScaledDecimal(priceString,    priceFactor);
    const ScaledDecimal quantity = parseScaledDecimal(quantityString, quantityFactor);

    if (!price.ok() || !quantity.ok())
        return ParseResult::UnexpectedFormat;
    if (price.inexact || quantity.inexact)
        return ParseResult::PrecisionLoss;

    level.priceTicks   = price.value;
    level.quantityLots = quantity.value;
    return ParseResult::Success;
}

// Parses one side ("b" or "a").  Stops copying at kMaxPriceLevelsPerUpdate and
// reports truncation; the caller must never apply a truncated update.
[[nodiscard]] ParseResult parseSide(
    simdjson::ondemand::array& levelsArray,
    PriceLevel*                destination,
    uint32_t&                  levelCount,
    bool&                      truncated,
    int64_t                    priceFactor,
    int64_t                    quantityFactor) noexcept
{
    levelCount = 0u;
    truncated  = false;

    for (auto levelResult : levelsArray)
    {
        if (levelCount >= kMaxPriceLevelsPerUpdate)
        {
            truncated = true;
            break;
        }

        simdjson::ondemand::array levelArray;
        if (levelResult.get_array().get(levelArray) != simdjson::SUCCESS)
            return ParseResult::UnexpectedFormat;

        std::string_view priceString;
        std::string_view quantityString;
        int              elementIndex = 0;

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

        const ParseResult levelResultCode = convertLevel(
            priceString, quantityString, priceFactor, quantityFactor, destination[levelCount]);
        if (levelResultCode != ParseResult::Success)
            return levelResultCode;

        ++levelCount;
    }
    return ParseResult::Success;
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

    simdjson::ondemand::document doc;
    if (parser_.iterate(
            paddedJsonBuffer_,
            sourceBytes.size(),
            sourceBytes.size() + kSimdjsonPaddingBytes
        ).get(doc) != simdjson::SUCCESS)
        return ParseResult::InvalidJson;

    // The root must be a JSON object (catches valid scalars/arrays).
    simdjson::ondemand::object rootObject;
    if (doc.get_object().get(rootObject) != simdjson::SUCCESS)
        return ParseResult::InvalidJson;

    // Combined stream format: {"stream":"btcusdt@depth@100ms","data":{...}}
    std::string_view streamName;
    if (rootObject["stream"].get(streamName) != simdjson::SUCCESS)
        return ParseResult::UnexpectedFormat;

    SymbolId symbolId;
    if (!resolveSymbol(streamName, symbolId))
        return ParseResult::UnknownSymbol;

    const PrecisionTable& scales         = precision();
    const int64_t         priceFactor    = scales.priceFactor(symbolId);
    const int64_t         quantityFactor = scales.quantityFactor(symbolId);

    simdjson::ondemand::object dataObject;
    if (rootObject["data"].get(dataObject) != simdjson::SUCCESS)
        return ParseResult::UnexpectedFormat;

    // Fields are read in document order for simdjson ondemand efficiency.
    int64_t eventTimestampMs = 0;
    if (dataObject["E"].get(eventTimestampMs) != simdjson::SUCCESS)
        return ParseResult::UnexpectedFormat;

    uint64_t firstUpdateId = 0u;
    if (dataObject["U"].get(firstUpdateId) != simdjson::SUCCESS)
        return ParseResult::UnexpectedFormat;

    uint64_t finalUpdateId = 0u;
    if (dataObject["u"].get(finalUpdateId) != simdjson::SUCCESS)
        return ParseResult::UnexpectedFormat;

    simdjson::ondemand::array bidsArray;
    if (dataObject["b"].get(bidsArray) != simdjson::SUCCESS)
        return ParseResult::UnexpectedFormat;

    uint32_t    bidLevelCount = 0u;
    bool        bidsTruncated = false;
    ParseResult sideResult    = parseSide(bidsArray, destinationUpdate.bidLevels,
                                          bidLevelCount, bidsTruncated,
                                          priceFactor, quantityFactor);
    if (sideResult != ParseResult::Success)
        return sideResult;

    simdjson::ondemand::array asksArray;
    if (dataObject["a"].get(asksArray) != simdjson::SUCCESS)
        return ParseResult::UnexpectedFormat;

    uint32_t askLevelCount = 0u;
    bool     asksTruncated = false;
    sideResult = parseSide(asksArray, destinationUpdate.askLevels,
                           askLevelCount, asksTruncated,
                           priceFactor, quantityFactor);
    if (sideResult != ParseResult::Success)
        return sideResult;

    // isSynchronized and receiveTimestampTicks are set by the synchronizer and
    // the I/O thread respectively.
    destinationUpdate.symbolId              = symbolId;
    destinationUpdate.kind                  = DepthUpdateKind::Delta;
    destinationUpdate.eventTimestampMs      = eventTimestampMs;
    destinationUpdate.firstUpdateId         = firstUpdateId;
    destinationUpdate.finalUpdateId         = finalUpdateId;
    destinationUpdate.bidLevelCount         = bidLevelCount;
    destinationUpdate.askLevelCount         = askLevelCount;
    destinationUpdate.isSynchronized        = 0u;
    destinationUpdate.receiveTimestampTicks = 0u;

    if (bidsTruncated || asksTruncated)
        return ParseResult::LevelsTruncated;

    return ParseResult::Success;
}

// ---------------------------------------------------------------------------
// BinanceDepthParser::parseSnapshot
// ---------------------------------------------------------------------------

ParseResult BinanceDepthParser::parseSnapshot(
    std::span<const uint8_t> restBody,
    SymbolId                 symbolId,
    DepthUpdate&             destinationUpdate) noexcept
{
    if (restBody.empty() || restBody.size() > kMaxJsonFrameSize)
        return ParseResult::UnexpectedFormat;

    if (static_cast<std::size_t>(symbolId) >= static_cast<std::size_t>(SymbolId::Count))
        return ParseResult::UnknownSymbol;

    std::memcpy(paddedJsonBuffer_, restBody.data(), restBody.size());
    std::memset(paddedJsonBuffer_ + restBody.size(), 0, kSimdjsonPaddingBytes);

    simdjson::ondemand::document doc;
    if (parser_.iterate(
            paddedJsonBuffer_,
            restBody.size(),
            restBody.size() + kSimdjsonPaddingBytes
        ).get(doc) != simdjson::SUCCESS)
        return ParseResult::InvalidJson;

    simdjson::ondemand::object rootObject;
    if (doc.get_object().get(rootObject) != simdjson::SUCCESS)
        return ParseResult::InvalidJson;

    const PrecisionTable& scales         = precision();
    const int64_t         priceFactor    = scales.priceFactor(symbolId);
    const int64_t         quantityFactor = scales.quantityFactor(symbolId);

    uint64_t lastUpdateId = 0u;
    if (rootObject["lastUpdateId"].get(lastUpdateId) != simdjson::SUCCESS || lastUpdateId == 0u)
        return ParseResult::UnexpectedFormat;

    simdjson::ondemand::array bidsArray;
    if (rootObject["bids"].get(bidsArray) != simdjson::SUCCESS)
        return ParseResult::UnexpectedFormat;

    uint32_t    bidLevelCount = 0u;
    bool        bidsTruncated = false;
    ParseResult sideResult    = parseSide(bidsArray, destinationUpdate.bidLevels,
                                          bidLevelCount, bidsTruncated,
                                          priceFactor, quantityFactor);
    if (sideResult != ParseResult::Success)
        return sideResult;

    simdjson::ondemand::array asksArray;
    if (rootObject["asks"].get(asksArray) != simdjson::SUCCESS)
        return ParseResult::UnexpectedFormat;

    uint32_t askLevelCount = 0u;
    bool     asksTruncated = false;
    sideResult = parseSide(asksArray, destinationUpdate.askLevels,
                           askLevelCount, asksTruncated,
                           priceFactor, quantityFactor);
    if (sideResult != ParseResult::Success)
        return sideResult;

    if (bidsTruncated || asksTruncated)
        return ParseResult::LevelsTruncated;

    destinationUpdate.symbolId              = symbolId;
    destinationUpdate.kind                  = DepthUpdateKind::Snapshot;
    destinationUpdate.eventTimestampMs      = 0;
    destinationUpdate.firstUpdateId         = lastUpdateId;
    destinationUpdate.finalUpdateId         = lastUpdateId;
    destinationUpdate.bidLevelCount         = bidLevelCount;
    destinationUpdate.askLevelCount         = askLevelCount;
    destinationUpdate.isSynchronized        = 1u;
    destinationUpdate.receiveTimestampTicks = 0u;
    return ParseResult::Success;
}

}  // namespace arbitrage::exchange
