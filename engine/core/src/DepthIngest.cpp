#include "core/inc/DepthIngest.hpp"

namespace arbitrage::core {

using namespace arbitrage::exchange;

ParseResult DepthIngest::parse(std::span<const uint8_t> frameBytes,
                               DepthUpdate&             update) noexcept
{
    return parser_.parseFrame(frameBytes, update);
}

DepthIngest::Outcome DepthIngest::admit(ParseResult  parseResult,
                                        uint64_t     receiveTimestampTicks,
                                        DepthUpdate& update) noexcept
{
    switch (parseResult)
    {
    case ParseResult::Success:
        break;

    case ParseResult::LevelsTruncated:
        return { Action::ReconnectTruncated, update.symbolId };

    case ParseResult::PrecisionLoss:
        return { Action::PrecisionLoss, update.symbolId };

    case ParseResult::InvalidJson:
    case ParseResult::UnknownSymbol:
    case ParseResult::UnexpectedFormat:
    default:
        // Not a depth frame we can read.  If it was a depth update, the next
        // frame for that symbol shows the gap.
        return { Action::Ignore, update.symbolId };
    }

    update.receiveTimestampTicks = receiveTimestampTicks;

    BinanceBookSynchronizer& sync = synchronizer(update.symbolId);
    const bool shouldForward      = sync.onUpdate(update);

    if (sync.syncState() == SyncState::GapDetected)
    {
        sync.onDisconnected();
        return { Action::ReconnectGap, update.symbolId };
    }

    if (sync.syncState() == SyncState::SnapshotStale)
        return { Action::ReseedSymbol, update.symbolId };

    return { shouldForward ? Action::Forward : Action::Ignore, update.symbolId };
}

DepthIngest::SeedResult DepthIngest::seed(SymbolId                 symbol,
                                          std::span<const uint8_t> restBody,
                                          DepthUpdate&             snapshotOut) noexcept
{
    const ParseResult parsed = parser_.parseSnapshot(restBody, symbol, snapshotOut);

    if (parsed == ParseResult::PrecisionLoss)
        return SeedResult::PrecisionLoss;

    // Includes a lastUpdateId of 0 and a body that is an error object: seeding
    // the book from a response we cannot account for would corrupt it.
    if (parsed != ParseResult::Success)
        return SeedResult::Retry;

    BinanceBookSynchronizer& sync = synchronizer(symbol);
    sync.onSnapshot(snapshotOut.finalUpdateId);

    return sync.syncState() == SyncState::Synchronized ? SeedResult::Seeded
                                                       : SeedResult::Retry;
}

bool DepthIngest::popSplicedUpdate(SymbolId symbol, DepthUpdate& out) noexcept
{
    return synchronizer(symbol).popSplicedUpdate(out);
}

void DepthIngest::onConnected() noexcept
{
    btcUsdt_.onConnected();
    ethUsdt_.onConnected();
    ethBtc_.onConnected();
}

void DepthIngest::onDisconnected() noexcept
{
    btcUsdt_.onDisconnected();
    ethUsdt_.onDisconnected();
    ethBtc_.onDisconnected();
}

BinanceBookSynchronizer& DepthIngest::synchronizer(SymbolId symbol) noexcept
{
    switch (symbol)
    {
    case SymbolId::BtcUsdt: return btcUsdt_;
    case SymbolId::EthUsdt: return ethUsdt_;
    case SymbolId::EthBtc:  return ethBtc_;
    default:                return btcUsdt_;  // unreachable
    }
}

}  // namespace arbitrage::core
