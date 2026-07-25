#include "replay/inc/ReplayEngine.hpp"

#include "book/inc/BookChecksum.hpp"
#include "book/inc/ThreeSymbolBook.hpp"
#include "exchange/inc/BinanceDepthParser.hpp"
#include "exchange/inc/BinanceTypes.hpp"
#include "harness/inc/MarketDataRecorder.hpp"
#include "harness/inc/RawMessageRecord.hpp"

#include <span>

namespace arbitrage::replay {

using namespace arbitrage::book;
using namespace arbitrage::exchange;
using namespace arbitrage::harness;

// ---------------------------------------------------------------------------
// SymbolReplayState — per-symbol sequence tracker for offline replay.
//
// Mirrors the core sequencing rules from BinanceBookSynchronizer::onUpdate()
// (Synchronized state) without the REST snapshot dependency:
//   • First update per symbol is accepted unconditionally.
//   • Subsequent updates must satisfy U ≤ lastFinalUpdateId+1 ≤ u.
//   • Old updates (u < lastFinalUpdateId+1) are silently skipped.
//   • Gap (U > lastFinalUpdateId+1): gapCount incremented, state reset.
// ---------------------------------------------------------------------------
namespace {

struct SymbolReplayState
{
    uint64_t lastFinalUpdateId{ 0u };
    uint64_t gapCount{ 0u };

    // Sets update.isSynchronized and returns true when the update is in-sequence.
    [[nodiscard]] bool processUpdate(DepthUpdate& update) noexcept
    {
        if (lastFinalUpdateId == 0u)
        {
            // First update for this symbol in this replay run — accept.
            update.isSynchronized = 1u;
            lastFinalUpdateId     = update.finalUpdateId;
            return true;
        }

        const uint64_t expectedNextId = lastFinalUpdateId + 1u;

        if (update.finalUpdateId < expectedNextId)
        {
            // Old update: entirely within a range we already processed. Skip.
            update.isSynchronized = 0u;
            return false;
        }

        if (update.firstUpdateId > expectedNextId)
        {
            // Gap: sequence numbers are missing.
            update.isSynchronized = 0u;
            lastFinalUpdateId     = 0u;  // re-sync from next first update
            ++gapCount;
            return false;
        }

        // update.firstUpdateId <= expectedNextId <= update.finalUpdateId — valid.
        update.isSynchronized = 1u;
        lastFinalUpdateId     = update.finalUpdateId;
        return true;
    }

    void reset() noexcept
    {
        lastFinalUpdateId = 0u;
        gapCount          = 0u;
    }
};

}  // namespace

// ---------------------------------------------------------------------------
// ReplayEngine::replay
// ---------------------------------------------------------------------------

ReplayEngine::ReplayResult ReplayEngine::replay(
    std::string_view recordingFilePath) noexcept
{
    ReplayResult result{};

    MarketDataReplayReader reader{ recordingFilePath };
    if (!reader.isValid())
    {
        return result;
    }

    ThreeSymbolBook    book;
    BinanceDepthParser parser;

    static constexpr std::size_t kSymbolCount =
        static_cast<std::size_t>(SymbolId::Count);

    SymbolReplayState symbolStates[kSymbolCount];
    for (SymbolReplayState& state : symbolStates)
    {
        state.reset();
    }

    RawMessageRecord record{};

    while (reader.readNextRecord(record))
    {
        ++result.totalFramesReplayed;

        if (record.messageLengthBytes == 0u)
        {
            continue;
        }

        DepthUpdate update{};
        const ParseResult parseResult = parser.parseFrame(
            std::span<const uint8_t>{
                reinterpret_cast<const uint8_t*>(record.rawMessageBytes),
                static_cast<std::size_t>(record.messageLengthBytes) },
            update);

        if (parseResult != ParseResult::Success)
        {
            continue;
        }

        const std::size_t symbolIndex = static_cast<std::size_t>(update.symbolId);
        if (symbolIndex >= kSymbolCount)
        {
            continue;
        }

        const bool isSynchronized =
            symbolStates[symbolIndex].processUpdate(update);

        if (isSynchronized)
        {
            ++result.totalSynchronizedUpdates;
        }

        // OrderBook::applyDepthUpdate() ignores the update when
        // update.isSynchronized == 0, so it is safe to call unconditionally.
        book.applyDepthUpdate(update);
    }

    // Aggregate gap counts from all three per-symbol trackers.
    for (const SymbolReplayState& state : symbolStates)
    {
        result.totalGapsDetected += state.gapCount;
    }

    // Compute final per-symbol book checksums.
    result.finalBtcUsdtChecksum =
        computeChecksum(book.bookForSymbol(SymbolId::BtcUsdt));
    result.finalEthUsdtChecksum =
        computeChecksum(book.bookForSymbol(SymbolId::EthUsdt));
    result.finalEthBtcChecksum =
        computeChecksum(book.bookForSymbol(SymbolId::EthBtc));

    return result;
}

}  // namespace arbitrage::replay
