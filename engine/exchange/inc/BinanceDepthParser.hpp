#pragma once

// BinanceDepthParser.hpp — converts raw JSON bytes from the Binance combined
// WebSocket stream into a DepthUpdate struct.
//
// This is the ONLY file in the engine that includes simdjson or touches raw JSON.
// Everything above this layer works exclusively with fixed-point binary structs.
//
// Threading model:
//   One BinanceDepthParser instance per I/O thread.
//   parseFrame() must be called from the I/O thread only.
//   Not thread-safe; the parser reuses internal buffers between calls.
//
// Fixed-point conversion (no floating-point arithmetic):
//   "50000.01" × 100  = 5000001   (BTCUSDT price)
//   "1.50000"  × 100000 = 150000  (BTCUSDT quantity)
//   "0.1"      × 100  = 10        (trailing-zero omission handled correctly)

#include "exchange/inc/BinanceTypes.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include <simdjson.h>

namespace arbitrage::exchange {

// ---------------------------------------------------------------------------
enum class ParseResult : uint8_t
{
    Success,
    InvalidJson,        // simdjson rejected the document
    UnknownSymbol,      // stream name not in {btcusdt, ethusdt, ethbtc}@depth
    UnexpectedFormat,   // expected field missing or wrong type
    LevelsTruncated,    // more levels than kMaxPriceLevelsPerUpdate: must never be applied
    PrecisionLoss,      // a price/quantity had non-zero digits beyond the active scale
};

[[nodiscard]] const char* parseResultToString(ParseResult result) noexcept;

// ---------------------------------------------------------------------------
// decimalStringToTicks — pure conversion helper, exposed for unit testing.
//
// Converts a decimal ASCII string (e.g. "50000.01") to an int64_t by
// multiplying by precisionFactor.  No floating-point arithmetic is used.
// Trailing-zero omission is handled: "50000.1" × 100 = 5000010.
// Returns 0 on any malformed input.
// ---------------------------------------------------------------------------
[[nodiscard]] int64_t decimalStringToTicks(std::string_view decimalString,
                                           int64_t          precisionFactor) noexcept;

// ---------------------------------------------------------------------------
class BinanceDepthParser
{
    // Internal buffer large enough for any Binance @100ms depth-update frame
    // (typically < 4 KB) plus the padding simdjson requires for safe SIMD reads.
    // This avoids any per-call heap allocation — the buffer is reused across
    // all parseFrame() invocations on the same instance.
    static constexpr std::size_t kMaxJsonFrameSize     = 16'384u;
    static constexpr std::size_t kSimdjsonPaddingBytes = 64u;   // == simdjson::SIMDJSON_PADDING

    simdjson::ondemand::parser parser_;
    alignas(64) char           paddedJsonBuffer_[kMaxJsonFrameSize + kSimdjsonPaddingBytes];

public:
    BinanceDepthParser() = default;

    BinanceDepthParser(const BinanceDepthParser&)            = delete;
    BinanceDepthParser& operator=(const BinanceDepthParser&) = delete;

    // -----------------------------------------------------------------------
    // parseFrame — I/O thread, called once per inbound WebSocket text frame.
    //
    // sourceBytes must point to a null-free JSON document; the span must
    // remain valid for the duration of this call (the parser reads from it
    // via a padded internal copy to ensure safe SIMD operations).
    //
    // On success: destinationUpdate is fully populated EXCEPT for:
    //   isSynchronized      — set by BinanceBookSynchronizer
    //   receiveTimestampTicks — stamped by IoThread before this call
    // -----------------------------------------------------------------------
    [[nodiscard]] ParseResult parseFrame(
        std::span<const uint8_t> sourceBytes,
        DepthUpdate&             destinationUpdate) noexcept;

    // -----------------------------------------------------------------------
    // parseSnapshot — cold path, one REST /api/v3/depth response body.
    //
    //   {"lastUpdateId":N,"bids":[["p","q"],...],"asks":[["p","q"],...]}
    //
    // On Success destinationUpdate is a complete Snapshot element: kind =
    // Snapshot, isSynchronized = 1, symbolId as given, and both update ids = N.
    // A snapshot with more levels than the element holds is reported as
    // LevelsTruncated and must not be used; PrecisionLoss is reported exactly as
    // for the stream.
    // -----------------------------------------------------------------------
    [[nodiscard]] ParseResult parseSnapshot(
        std::span<const uint8_t> restBody,
        SymbolId                 symbolId,
        DepthUpdate&             destinationUpdate) noexcept;
};

}  // namespace arbitrage::exchange
