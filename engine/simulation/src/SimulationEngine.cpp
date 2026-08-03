#include "simulation/inc/SimulationEngine.hpp"

#include "book/inc/BookChecksum.hpp"
#include "book/inc/CrossRateSnapshot.hpp"
#include "book/inc/ThreeSymbolBook.hpp"
#include "exchange/inc/BinanceDepthParser.hpp"
#include "exchange/inc/BinanceTypes.hpp"
#include "harness/inc/MarketDataRecorder.hpp"
#include "harness/inc/RawMessageRecord.hpp"
#include "strategy/inc/StrategyEngine.hpp"

#include <span>

namespace arbitrage::simulation {

using namespace arbitrage::book;
using namespace arbitrage::exchange;
using namespace arbitrage::harness;
using namespace arbitrage::strategy;

// ---------------------------------------------------------------------------
// Per-symbol sequence tracker (same logic as ReplayEngine::SymbolReplayState).
// ---------------------------------------------------------------------------
namespace {

struct SymbolReplayState
{
    uint64_t lastFinalUpdateId{ 0u };
    uint64_t gapCount{ 0u };

    [[nodiscard]] bool processUpdate(DepthUpdate& update) noexcept
    {
        if (lastFinalUpdateId == 0u)
        {
            update.isSynchronized = 1u;
            lastFinalUpdateId     = update.finalUpdateId;
            return true;
        }

        const uint64_t expectedNextId = lastFinalUpdateId + 1u;

        if (update.finalUpdateId < expectedNextId)
        {
            update.isSynchronized = 0u;
            return false;
        }

        if (update.firstUpdateId > expectedNextId)
        {
            update.isSynchronized = 0u;
            lastFinalUpdateId     = 0u;
            ++gapCount;
            return false;
        }

        update.isSynchronized = 1u;
        lastFinalUpdateId     = update.finalUpdateId;
        return true;
    }

    void reset() noexcept { lastFinalUpdateId = 0u; gapCount = 0u; }
};

}  // namespace

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

SimulationEngine::SimulationEngine(LatencyModel latencyModel) noexcept
    : latencyModel_{ latencyModel }
{}

// ---------------------------------------------------------------------------
// enqueuePendingFill
// ---------------------------------------------------------------------------

void SimulationEngine::enqueuePendingFill(
    const TriangularOpportunity& signal,
    uint32_t                     signalFrameIndex,
    uint32_t                     fillFrameIndex) noexcept
{
    if (pendingCount_ >= kMaxPendingFills)
        return;  // queue full — rate-limit; drop this signal

    for (PendingFill& slot : pendingQueue_)
    {
        if (!slot.isOccupied)
        {
            slot.signal            = signal;
            slot.signalFrameIndex  = signalFrameIndex;  // stored explicitly
            slot.fillFrameIndex    = fillFrameIndex;
            slot.isOccupied        = true;
            ++pendingCount_;
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// processExpiredFills
// ---------------------------------------------------------------------------

void SimulationEngine::processExpiredFills(
    const CrossRateSnapshot& fillSnapshot,
    uint32_t                 currentFrameIndex,
    uint64_t&                totalFillsAttempted) noexcept
{
    for (PendingFill& slot : pendingQueue_)
    {
        if (!slot.isOccupied)
            continue;
        if (slot.fillFrameIndex > currentFrameIndex)
            continue;

        // This order was committed at signal time; always attempt the fill.
        const SimulatedTriangularFill fill =
            FillSimulator::simulate(slot.signal, fillSnapshot,
                                    slot.signalFrameIndex,  // explicit; no subtraction
                                    currentFrameIndex);
        pnlTracker_.recordFill(fill);
        ++totalFillsAttempted;
        slot.isOccupied = false;
        --pendingCount_;
    }
}

// ---------------------------------------------------------------------------
// simulate
// ---------------------------------------------------------------------------

SimulationResult SimulationEngine::simulate(
    std::string_view recordingFilePath) noexcept
{
    SimulationResult result{};

    // Guard: MarketDataReplayReader calls std::abort() on missing files.
    {
        std::FILE* checkFile =
            std::fopen(std::string{ recordingFilePath }.c_str(), "rb");
        if (checkFile == nullptr)
            return result;
        std::fclose(checkFile);
    }

    MarketDataReplayReader reader{ recordingFilePath };
    if (!reader.isValid())
        return result;

    // Reset all internal state for a fresh simulation run.
    pnlTracker_.reset();
    pendingCount_ = 0u;
    for (PendingFill& slot : pendingQueue_)
        slot.isOccupied = false;

    ThreeSymbolBook    book;
    BinanceDepthParser parser;
    StrategyEngine     strategyEngine;

    static constexpr std::size_t kSymbolCount =
        static_cast<std::size_t>(SymbolId::Count);

    SymbolReplayState symbolStates[kSymbolCount];
    for (SymbolReplayState& state : symbolStates)
        state.reset();

    uint32_t currentFrameIndex = 0u;
    RawMessageRecord record{};

    while (reader.readNextRecord(record))
    {
        if (record.messageLengthBytes == 0u)
            continue;

        DepthUpdate update{};
        const ParseResult parseResult = parser.parseFrame(
            std::span<const uint8_t>{
                reinterpret_cast<const uint8_t*>(record.rawMessageBytes),
                static_cast<std::size_t>(record.messageLengthBytes) },
            update);

        if (parseResult != ParseResult::Success)
            continue;

        const std::size_t symbolIndex = static_cast<std::size_t>(update.symbolId);
        if (symbolIndex >= kSymbolCount)
            continue;

        symbolStates[symbolIndex].processUpdate(update);
        book.applyDepthUpdate(update);

        // Both counters advance only on valid frames so they stay in sync.
        ++currentFrameIndex;
        ++result.totalFramesReplayed;
        const CrossRateSnapshot snapshot = captureFromBook(book);

        // -----------------------------------------------------------------------
        // 1. Process pending fills whose fill frame has arrived.
        // -----------------------------------------------------------------------
        processExpiredFills(snapshot, currentFrameIndex, result.totalFillsAttempted);

        // -----------------------------------------------------------------------
        // 2. Evaluate strategy and queue new signals.
        // -----------------------------------------------------------------------
        if (snapshot.allSymbolsSynchronized)
        {
            const TriangularOpportunity signal = strategyEngine.evaluate(snapshot);

            if (signal.isProfitable() && pendingCount_ < kMaxPendingFills)
            {
                enqueuePendingFill(signal, currentFrameIndex,
                    latencyModel_.fillFrameIndex(currentFrameIndex));
                ++result.totalSignalsDetected;
            }
        }
    }

    // -----------------------------------------------------------------------
    // 3. Process any remaining pending fills at the last-seen snapshot.
    //    (Fills still in the queue at recording end are processed against the
    //     final book state — they would have been filled after the recording.)
    // -----------------------------------------------------------------------
    const CrossRateSnapshot finalSnapshot = captureFromBook(book);
    for (PendingFill& slot : pendingQueue_)
    {
        if (!slot.isOccupied)
            continue;
        const SimulatedTriangularFill fill =
            FillSimulator::simulate(slot.signal, finalSnapshot,
                                    slot.signalFrameIndex,  // explicit; no subtraction
                                    currentFrameIndex);
        pnlTracker_.recordFill(fill);
        ++result.totalFillsAttempted;
        slot.isOccupied = false;
        --pendingCount_;
    }

    // -----------------------------------------------------------------------
    // 4. Populate result from tracker and book checksums.
    // -----------------------------------------------------------------------
    result.totalFillsCompleted         = pnlTracker_.totalFills();
    result.totalFillsMissed            = pnlTracker_.totalMissed();
    result.cumulativePnlUsdtTicks      = pnlTracker_.cumulativePnlUsdtTicks();
    result.maximumDrawdownUsdtTicks    = pnlTracker_.maximumDrawdownUsdtTicks();
    result.bestFillNetBasisPoints      = pnlTracker_.bestFillNetBasisPoints();
    result.worstFillNetBasisPoints     = pnlTracker_.worstFillNetBasisPoints();
    result.totalNotionalDeployedUsdtTicks =
        pnlTracker_.totalNotionalDeployedUsdtTicks();

    if (result.totalNotionalDeployedUsdtTicks > 0u)
    {
        result.cumulativePnlBasisPoints =
            result.cumulativePnlUsdtTicks * 10'000LL /
            static_cast<int64_t>(result.totalNotionalDeployedUsdtTicks);
    }

    result.finalBtcUsdtChecksum = computeChecksum(book.bookForSymbol(SymbolId::BtcUsdt));
    result.finalEthUsdtChecksum = computeChecksum(book.bookForSymbol(SymbolId::EthUsdt));
    result.finalEthBtcChecksum  = computeChecksum(book.bookForSymbol(SymbolId::EthBtc));

    return result;
}

}  // namespace arbitrage::simulation
