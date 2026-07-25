#pragma once

// ReplayEngine.hpp — offline deterministic replay of MarketDataRecorder recordings.
//
// Reads every RawMessageRecord from a .bin file written by MarketDataRecorder,
// parses JSON → DepthUpdate via BinanceDepthParser, performs per-symbol sequence
// validation (equivalent to BinanceBookSynchronizer's Synchronized state but
// without the REST snapshot dependency), and applies the results to a
// ThreeSymbolBook.
//
// Returns a ReplayResult with frame counts, gap counts, and per-symbol
// BookChecksums.  Two replays of the same file must produce identical results —
// that is the determinism guarantee.
//
// No network, no TLS, no WebSocket — purely offline.
// Implementation in ReplayEngine.cpp.

#include "book/inc/BookChecksum.hpp"

#include <cstdint>
#include <string_view>

namespace arbitrage::replay {

// ---------------------------------------------------------------------------
class ReplayEngine
{
public:
    struct ReplayResult
    {
        uint64_t totalFramesReplayed{ 0u };
        uint64_t totalSynchronizedUpdates{ 0u };  // updates whose isSynchronized == 1
        uint64_t totalGapsDetected{ 0u };          // sequence breaks across all symbols
        arbitrage::book::BookChecksum finalBtcUsdtChecksum{};
        arbitrage::book::BookChecksum finalEthUsdtChecksum{};
        arbitrage::book::BookChecksum finalEthBtcChecksum{};
    };

    // Replays the entire recording file and returns aggregated statistics.
    //
    // Returns a zeroed ReplayResult if the file cannot be opened.
    // Internal state (book, parser, sequence counters) is fully reset at the
    // start of each call, so replay() may be called multiple times.
    [[nodiscard]] ReplayResult replay(std::string_view recordingFilePath) noexcept;
};

}  // namespace arbitrage::replay
