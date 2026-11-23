#include <gtest/gtest.h>

#include "book/inc/CrossRateSnapshot.hpp"
#include "book/inc/OrderBook.hpp"
#include "book/inc/ThreeSymbolBook.hpp"
#include "core/inc/DepthIngest.hpp"
#include "exchange/inc/BinanceDepthParser.hpp"
#include "exchange/inc/BinanceTypes.hpp"

#include <cstdio>
#include <memory>
#include <span>
#include <string>

// DepthIntegrityTests.cpp — the rules that keep the order books honest:
//   * a frame is never applied partially (too many levels) or silently dropped;
//   * the book is seeded from a REST snapshot, not built from deltas alone;
//   * a book the I/O thread no longer vouches for is emptied and refuses deltas
//     until it is seeded again, and the strategy sees that as "not synchronised".
//
// Everything is offline: hand-built frames and snapshot bodies, no sockets.
// Prices/quantities use the default (legacy) precision scales:
//   BTCUSDT price x100, qty x100000;  ETHUSDT price x100, qty x10000;
//   ETHBTC  price x1000000, qty x10000.

using arbitrage::book::OrderBook;
using arbitrage::book::ThreeSymbolBook;
using arbitrage::book::captureFromBook;
using arbitrage::core::DepthIngest;
using arbitrage::exchange::BinanceDepthParser;
using arbitrage::exchange::DepthUpdate;
using arbitrage::exchange::DepthUpdateKind;
using arbitrage::exchange::ParseResult;
using arbitrage::exchange::SymbolId;
using arbitrage::exchange::SyncState;

namespace {

std::span<const uint8_t> bytesOf(const std::string& text) noexcept
{
    return { reinterpret_cast<const uint8_t*>(text.data()), text.size() };
}

// "base.cc" with `offsetCents` added: unique, strictly increasing prices.
std::string priceString(int base, int offsetCents)
{
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%d.%02d", base + offsetCents / 100, offsetCents % 100);
    return buffer;
}

// Same price in the REST format (8 decimals, zero padded).
std::string restPriceString(int base, int offsetCents)
{
    return priceString(base, offsetCents) + "000000";
}

// A BTCUSDT depth frame with `bidCount` bids below 50000 and `askCount` asks
// above it.  Bids descend from 49999.99, asks ascend from 50000.01.
std::string btcFrame(uint64_t firstId, uint64_t finalId, int bidCount, int askCount)
{
    std::string frame =
        R"({"stream":"btcusdt@depth@100ms","data":{"e":"depthUpdate","E":1753286400000,"s":"BTCUSDT","U":)"
        + std::to_string(firstId) + R"(,"u":)" + std::to_string(finalId) + R"(,"b":[)";
    for (int i = 0; i < bidCount; ++i)
    {
        if (i != 0) frame += ',';
        frame += R"([")" + priceString(40000, 9999 - i) + R"(","1.00000"])";
    }
    frame += R"(],"a":[)";
    for (int i = 0; i < askCount; ++i)
    {
        if (i != 0) frame += ',';
        frame += R"([")" + priceString(50000, 1 + i) + R"(","2.00000"])";
    }
    frame += "]}}";
    return frame;
}

// A BTCUSDT REST snapshot body.
std::string btcSnapshot(uint64_t lastUpdateId, int bidCount, int askCount,
                        const std::string& firstBidOverride = {})
{
    std::string body = R"({"lastUpdateId":)" + std::to_string(lastUpdateId) + R"(,"bids":[)";
    for (int i = 0; i < bidCount; ++i)
    {
        if (i != 0) body += ',';
        const std::string price = (i == 0 && !firstBidOverride.empty())
            ? firstBidOverride : restPriceString(40000, 9999 - i);
        body += R"([")" + price + R"(","1.00000000"])";
    }
    body += R"(],"asks":[)";
    for (int i = 0; i < askCount; ++i)
    {
        if (i != 0) body += ',';
        body += R"([")" + restPriceString(50000, 1 + i) + R"(","2.00000000"])";
    }
    body += "]}";
    return body;
}

DepthUpdate deltaOf(SymbolId symbol, int64_t bidTicks, int64_t bidQty, int64_t askTicks, int64_t askQty)
{
    DepthUpdate update{};
    update.symbolId       = symbol;
    update.kind           = DepthUpdateKind::Delta;
    update.isSynchronized = 1u;
    update.bidLevelCount  = bidQty >= 0 ? 1u : 0u;
    update.askLevelCount  = askQty >= 0 ? 1u : 0u;
    update.bidLevels[0]   = { bidTicks, bidQty };
    update.askLevels[0]   = { askTicks, askQty };
    return update;
}

DepthUpdate invalidateOf(SymbolId symbol)
{
    DepthUpdate update{};
    update.symbolId       = symbol;
    update.kind           = DepthUpdateKind::Invalidate;
    update.isSynchronized = 0u;
    return update;
}

// The frame/snapshot parsers write ~4 KB each: keep them off the stack.
struct Update { std::unique_ptr<DepthUpdate> value = std::make_unique<DepthUpdate>(); DepthUpdate& operator*() { return *value; } DepthUpdate* operator->() { return value.get(); } };

}  // namespace

// ===========================================================================
// Parser: capacity and snapshots
// ===========================================================================

TEST(DepthParserCapacity, AFrameWithManyChangedLevelsIsParsedWhole)
{
    // Measured on the live stream: single events carry up to ~76 levels per
    // side.  With the old 20-level cap such events were truncated.
    BinanceDepthParser parser;
    Update update;
    const std::string frame = btcFrame(100, 110, 100, 100);

    ASSERT_EQ(parser.parseFrame(bytesOf(frame), *update), ParseResult::Success);
    EXPECT_EQ(update->bidLevelCount, 100u);
    EXPECT_EQ(update->askLevelCount, 100u);
    EXPECT_EQ(update->kind, DepthUpdateKind::Delta);
    EXPECT_EQ(update->bidLevels[99].priceTicks, 4'000'000 + 9999 - 99);
}

TEST(DepthParserCapacity, ExactlyTheCapacityIsAccepted)
{
    BinanceDepthParser parser;
    Update update;
    const std::string frame = btcFrame(1, 2, 128, 128);

    ASSERT_EQ(parser.parseFrame(bytesOf(frame), *update), ParseResult::Success);
    EXPECT_EQ(update->bidLevelCount, 128u);
    EXPECT_EQ(update->askLevelCount, 128u);
}

TEST(DepthParserCapacity, OneLevelOverTheCapacityIsReportedNotApplied)
{
    BinanceDepthParser parser;
    Update update;

    EXPECT_EQ(parser.parseFrame(bytesOf(btcFrame(1, 2, 129, 1)), *update), ParseResult::LevelsTruncated);
    EXPECT_EQ(parser.parseFrame(bytesOf(btcFrame(1, 2, 1, 129)), *update), ParseResult::LevelsTruncated);
}

TEST(DepthParserCapacity, ParsingADeltaOverwritesAnyPreviousKind)
{
    BinanceDepthParser parser;
    Update update;
    update->kind = DepthUpdateKind::Snapshot;

    ASSERT_EQ(parser.parseFrame(bytesOf(btcFrame(1, 2, 1, 1)), *update), ParseResult::Success);
    EXPECT_EQ(update->kind, DepthUpdateKind::Delta);
}

TEST(DepthParserSnapshot, ParsesARealShapedRestBody)
{
    BinanceDepthParser parser;
    Update update;
    const std::string body = btcSnapshot(1027024, 3, 2);

    ASSERT_EQ(parser.parseSnapshot(bytesOf(body), SymbolId::BtcUsdt, *update), ParseResult::Success);

    EXPECT_EQ(update->kind,           DepthUpdateKind::Snapshot);
    EXPECT_EQ(update->symbolId,       SymbolId::BtcUsdt);
    EXPECT_EQ(update->isSynchronized, 1u);
    EXPECT_EQ(update->firstUpdateId,  1027024u);
    EXPECT_EQ(update->finalUpdateId,  1027024u);
    ASSERT_EQ(update->bidLevelCount,  3u);
    ASSERT_EQ(update->askLevelCount,  2u);
    EXPECT_EQ(update->bidLevels[0].priceTicks,   4'000'000 + 9999);  // 49999.99 x100
    EXPECT_EQ(update->bidLevels[0].quantityLots, 100'000);           // 1.00000000 x1e5
    EXPECT_EQ(update->askLevels[0].priceTicks,   5'000'001);         // 50000.01 x100
    EXPECT_EQ(update->askLevels[0].quantityLots, 200'000);
}

TEST(DepthParserSnapshot, TheFullRestDepthOfOneHundredLevelsFits)
{
    BinanceDepthParser parser;
    Update update;
    const std::string body = btcSnapshot(5, 100, 100);

    ASSERT_EQ(parser.parseSnapshot(bytesOf(body), SymbolId::BtcUsdt, *update), ParseResult::Success);
    EXPECT_EQ(update->bidLevelCount, 100u);
    EXPECT_EQ(update->askLevelCount, 100u);
}

TEST(DepthParserSnapshot, MoreLevelsThanTheElementHoldsIsRejected)
{
    BinanceDepthParser parser;
    Update update;
    EXPECT_EQ(parser.parseSnapshot(bytesOf(btcSnapshot(5, 129, 1)), SymbolId::BtcUsdt, *update),
              ParseResult::LevelsTruncated);
}

TEST(DepthParserSnapshot, MissingOrZeroLastUpdateIdIsRejected)
{
    BinanceDepthParser parser;
    Update update;

    const std::string missing = R"({"bids":[],"asks":[]})";
    const std::string zero    = R"({"lastUpdateId":0,"bids":[],"asks":[]})";
    EXPECT_EQ(parser.parseSnapshot(bytesOf(missing), SymbolId::BtcUsdt, *update), ParseResult::UnexpectedFormat);
    EXPECT_EQ(parser.parseSnapshot(bytesOf(zero),    SymbolId::BtcUsdt, *update), ParseResult::UnexpectedFormat);
}

TEST(DepthParserSnapshot, AnErrorBodyOrGarbageIsRejected)
{
    BinanceDepthParser parser;
    Update update;

    const std::string error   = R"({"code":-1121,"msg":"Invalid symbol."})";
    const std::string garbage = "<html>502 Bad Gateway</html>";
    EXPECT_EQ(parser.parseSnapshot(bytesOf(error),   SymbolId::BtcUsdt, *update), ParseResult::UnexpectedFormat);
    EXPECT_EQ(parser.parseSnapshot(bytesOf(garbage), SymbolId::BtcUsdt, *update), ParseResult::InvalidJson);
    EXPECT_EQ(parser.parseSnapshot({}, SymbolId::BtcUsdt, *update), ParseResult::UnexpectedFormat);
}

TEST(DepthParserSnapshot, QuotingFinerThanTheScaleIsReportedAsPrecisionLoss)
{
    BinanceDepthParser parser;
    Update update;
    // 49999.995 does not fit the 0.01 tick: it must not be rounded away.
    const std::string body = btcSnapshot(7, 2, 1, "49999.99500000");

    EXPECT_EQ(parser.parseSnapshot(bytesOf(body), SymbolId::BtcUsdt, *update), ParseResult::PrecisionLoss);
}

TEST(DepthParserSnapshot, AnInvalidSymbolIsRejected)
{
    BinanceDepthParser parser;
    Update update;
    EXPECT_EQ(parser.parseSnapshot(bytesOf(btcSnapshot(7, 1, 1)), SymbolId::Count, *update),
              ParseResult::UnknownSymbol);
}

// ===========================================================================
// DepthIngest: what to do with each frame
// ===========================================================================

namespace {

// DepthIngest holds three synchronizers of 64 x ~4 KB buffered updates each.
struct IngestFixture
{
    std::unique_ptr<DepthIngest> ingest = std::make_unique<DepthIngest>();
    Update                       update;
    Update                       snapshot;

    IngestFixture() { ingest->onConnected(); }

    DepthIngest::Outcome frame(const std::string& json, uint64_t receiveTicks = 777u)
    {
        const ParseResult parsed = ingest->parse(bytesOf(json), *update);
        return ingest->admit(parsed, receiveTicks, *update);
    }

    DepthIngest::SeedResult seed(const std::string& body, SymbolId symbol = SymbolId::BtcUsdt)
    {
        return ingest->seed(symbol, bytesOf(body), *snapshot);
    }
};

}  // namespace

TEST(DepthIngestFlow, AFrameIsBufferedUntilTheSymbolIsSeeded)
{
    IngestFixture f;
    EXPECT_EQ(f.frame(btcFrame(101, 105, 1, 1)).action, DepthIngest::Action::Ignore);
}

TEST(DepthIngestFlow, SeededSymbolForwardsInSequenceDeltasStamped)
{
    IngestFixture f;
    ASSERT_EQ(f.seed(btcSnapshot(100, 2, 2)), DepthIngest::SeedResult::Seeded);

    const DepthIngest::Outcome first = f.frame(btcFrame(101, 105, 2, 2), 4242u);
    EXPECT_EQ(first.action, DepthIngest::Action::Forward);
    EXPECT_EQ(first.symbol, SymbolId::BtcUsdt);
    EXPECT_EQ(f.update->isSynchronized, 1u);
    EXPECT_EQ(f.update->receiveTimestampTicks, 4242u);
    EXPECT_EQ(f.update->kind, DepthUpdateKind::Delta);

    EXPECT_EQ(f.frame(btcFrame(106, 110, 1, 1)).action, DepthIngest::Action::Forward);
}

TEST(DepthIngestFlow, TheSeededSnapshotIsAWholeBookElement)
{
    IngestFixture f;
    ASSERT_EQ(f.seed(btcSnapshot(100, 4, 3)), DepthIngest::SeedResult::Seeded);

    EXPECT_EQ(f.snapshot->kind, DepthUpdateKind::Snapshot);
    EXPECT_EQ(f.snapshot->symbolId, SymbolId::BtcUsdt);
    EXPECT_EQ(f.snapshot->bidLevelCount, 4u);
    EXPECT_EQ(f.snapshot->askLevelCount, 3u);
    EXPECT_EQ(f.snapshot->finalUpdateId, 100u);
}

TEST(DepthIngestFlow, ADeltaWithManyLevelsIsForwardedNotTruncated)
{
    IngestFixture f;
    ASSERT_EQ(f.seed(btcSnapshot(100, 5, 5)), DepthIngest::SeedResult::Seeded);

    const DepthIngest::Outcome outcome = f.frame(btcFrame(101, 105, 90, 90));
    EXPECT_EQ(outcome.action, DepthIngest::Action::Forward);
    EXPECT_EQ(f.update->bidLevelCount, 90u);
}

TEST(DepthIngestFlow, AFrameOverTheCapacityIsNeverForwardedAndForcesAResync)
{
    IngestFixture f;
    ASSERT_EQ(f.seed(btcSnapshot(100, 5, 5)), DepthIngest::SeedResult::Seeded);

    EXPECT_EQ(f.frame(btcFrame(101, 105, 200, 1)).action, DepthIngest::Action::ReconnectTruncated);
}

TEST(DepthIngestFlow, QuotingFinerThanTheScaleStopsTheStream)
{
    IngestFixture f;
    ASSERT_EQ(f.seed(btcSnapshot(100, 2, 2)), DepthIngest::SeedResult::Seeded);

    const std::string finer =
        R"({"stream":"btcusdt@depth@100ms","data":{"e":"depthUpdate","E":1,"s":"BTCUSDT","U":101,"u":102,"b":[["50000.001","1.00000"]],"a":[]}})";
    EXPECT_EQ(f.frame(finer).action, DepthIngest::Action::PrecisionLoss);
}

TEST(DepthIngestFlow, ASequenceGapForcesAReconnect)
{
    IngestFixture f;
    ASSERT_EQ(f.seed(btcSnapshot(100, 2, 2)), DepthIngest::SeedResult::Seeded);
    ASSERT_EQ(f.frame(btcFrame(101, 105, 1, 1)).action, DepthIngest::Action::Forward);

    // 106..109 never arrived.
    EXPECT_EQ(f.frame(btcFrame(110, 115, 1, 1)).action, DepthIngest::Action::ReconnectGap);
    EXPECT_EQ(f.ingest->synchronizer(SymbolId::BtcUsdt).syncState(), SyncState::Connecting);
    EXPECT_EQ(f.ingest->synchronizer(SymbolId::BtcUsdt).gapCount(), 1u);
}

TEST(DepthIngestFlow, AFirstLiveFrameThatDoesNotSpliceReseedsInsteadOfStalling)
{
    // The synchroniser used to park itself in SnapshotStale here and the I/O
    // thread never looked again: the symbol froze on a stale book.
    IngestFixture f;
    ASSERT_EQ(f.seed(btcSnapshot(100, 2, 2)), DepthIngest::SeedResult::Seeded);

    const DepthIngest::Outcome outcome = f.frame(btcFrame(150, 160, 1, 1));  // U > S+1
    EXPECT_EQ(outcome.action, DepthIngest::Action::ReseedSymbol);
    EXPECT_EQ(outcome.symbol, SymbolId::BtcUsdt);

    // A fresher snapshot repairs it and the stream resumes.
    ASSERT_EQ(f.seed(btcSnapshot(159, 2, 2)), DepthIngest::SeedResult::Seeded);
    EXPECT_EQ(f.frame(btcFrame(160, 165, 1, 1)).action, DepthIngest::Action::Forward);
}

TEST(DepthIngestFlow, NonDepthFramesAreIgnored)
{
    IngestFixture f;
    ASSERT_EQ(f.seed(btcSnapshot(100, 2, 2)), DepthIngest::SeedResult::Seeded);

    EXPECT_EQ(f.frame("not json").action, DepthIngest::Action::Ignore);
    EXPECT_EQ(f.frame(R"({"result":null,"id":1})").action, DepthIngest::Action::Ignore);
    EXPECT_EQ(f.frame(R"({"stream":"solusdt@depth@100ms","data":{}})").action, DepthIngest::Action::Ignore);
}

TEST(DepthIngestFlow, AnIgnoredFrameLeavesTheSequenceIntact)
{
    IngestFixture f;
    ASSERT_EQ(f.seed(btcSnapshot(100, 2, 2)), DepthIngest::SeedResult::Seeded);
    ASSERT_EQ(f.frame("garbage").action, DepthIngest::Action::Ignore);
    EXPECT_EQ(f.frame(btcFrame(101, 105, 1, 1)).action, DepthIngest::Action::Forward);
}

TEST(DepthIngestFlow, OutOfSyncSymbolsAreIndependent)
{
    IngestFixture f;
    ASSERT_EQ(f.seed(btcSnapshot(100, 2, 2)), DepthIngest::SeedResult::Seeded);

    // ETHUSDT was never seeded: its frames are buffered, not forwarded.
    const std::string ethFrame =
        R"({"stream":"ethusdt@depth@100ms","data":{"e":"depthUpdate","E":1,"s":"ETHUSDT","U":7,"u":9,"b":[["3000.01","1.0000"]],"a":[]}})";
    EXPECT_EQ(f.frame(ethFrame).action, DepthIngest::Action::Ignore);
    EXPECT_EQ(f.frame(btcFrame(101, 105, 1, 1)).action, DepthIngest::Action::Forward);
}

// ===========================================================================
// DepthIngest: seeding from a REST snapshot
// ===========================================================================

TEST(DepthIngestSeed, UnusableBodiesAreRetriedAndNeverSeedTheBook)
{
    IngestFixture f;
    EXPECT_EQ(f.seed(R"({"code":-1003,"msg":"Too many requests."})"), DepthIngest::SeedResult::Retry);
    EXPECT_EQ(f.seed(R"({"lastUpdateId":0,"bids":[],"asks":[]})"),   DepthIngest::SeedResult::Retry);
    EXPECT_EQ(f.seed(""),                                            DepthIngest::SeedResult::Retry);
    EXPECT_EQ(f.ingest->synchronizer(SymbolId::BtcUsdt).syncState(), SyncState::Buffering);
}

TEST(DepthIngestSeed, ASnapshotFinerThanTheScaleIsNotRetried)
{
    IngestFixture f;
    EXPECT_EQ(f.seed(btcSnapshot(7, 2, 1, "49999.99500000")), DepthIngest::SeedResult::PrecisionLoss);
}

TEST(DepthIngestSeed, ASnapshotOlderThanTheBufferedStreamIsRetried)
{
    IngestFixture f;
    // The stream already moved far past the snapshot: no splice point.
    ASSERT_EQ(f.frame(btcFrame(500, 510, 1, 1)).action, DepthIngest::Action::Ignore);
    EXPECT_EQ(f.seed(btcSnapshot(100, 2, 2)), DepthIngest::SeedResult::Retry);
}

TEST(DepthIngestSeed, BufferedDeltasAfterTheSnapshotAreSplicedInOrder)
{
    IngestFixture f;
    ASSERT_EQ(f.frame(btcFrame(90, 99, 1, 1)).action,   DepthIngest::Action::Ignore);  // before S
    ASSERT_EQ(f.frame(btcFrame(100, 104, 1, 1)).action, DepthIngest::Action::Ignore);  // splice
    ASSERT_EQ(f.frame(btcFrame(105, 110, 1, 1)).action, DepthIngest::Action::Ignore);

    ASSERT_EQ(f.seed(btcSnapshot(100, 2, 2)), DepthIngest::SeedResult::Seeded);

    Update spliced;
    ASSERT_TRUE(f.ingest->popSplicedUpdate(SymbolId::BtcUsdt, *spliced));
    EXPECT_EQ(spliced->firstUpdateId, 100u);
    EXPECT_EQ(spliced->isSynchronized, 1u);
    ASSERT_TRUE(f.ingest->popSplicedUpdate(SymbolId::BtcUsdt, *spliced));
    EXPECT_EQ(spliced->firstUpdateId, 105u);
    EXPECT_FALSE(f.ingest->popSplicedUpdate(SymbolId::BtcUsdt, *spliced));

    // The stream continues from where the splice ended.
    EXPECT_EQ(f.frame(btcFrame(111, 115, 1, 1)).action, DepthIngest::Action::Forward);
}

TEST(DepthIngestSeed, ReconnectingForgetsEverything)
{
    IngestFixture f;
    ASSERT_EQ(f.seed(btcSnapshot(100, 2, 2)), DepthIngest::SeedResult::Seeded);
    f.ingest->onDisconnected();

    EXPECT_EQ(f.ingest->synchronizer(SymbolId::BtcUsdt).syncState(), SyncState::Connecting);
    EXPECT_EQ(f.frame(btcFrame(101, 105, 1, 1)).action, DepthIngest::Action::Ignore);
}

// ===========================================================================
// Books: snapshot / invalidate semantics
// ===========================================================================

namespace {

// A snapshot element with `levels` bids descending and asks ascending.
DepthUpdate snapshotOf(SymbolId symbol, int levels, int64_t midTicks)
{
    DepthUpdate update{};
    update.symbolId       = symbol;
    update.kind           = DepthUpdateKind::Snapshot;
    update.isSynchronized = 1u;
    update.bidLevelCount  = static_cast<uint32_t>(levels);
    update.askLevelCount  = static_cast<uint32_t>(levels);
    for (int i = 0; i < levels; ++i)
    {
        update.bidLevels[i] = { midTicks - 1 - i, 10 + i };
        update.askLevels[i] = { midTicks + 1 + i, 20 + i };
    }
    return update;
}

}  // namespace

TEST(BookIntegrity, AFreshBookAcceptsDeltasLikeReplayAndSimulationNeedIt)
{
    OrderBook book{ SymbolId::BtcUsdt };
    EXPECT_FALSE(book.isInvalidated());

    book.applyDepthUpdate(deltaOf(SymbolId::BtcUsdt, 100, 5, 101, 6));
    EXPECT_EQ(book.bestBidPriceTicks(), 100);
    EXPECT_EQ(book.bestAskPriceTicks(), 101);
}

TEST(BookIntegrity, ASnapshotSeedsTheBookWithTheRestingLiquidity)
{
    OrderBook book{ SymbolId::BtcUsdt };
    book.applyDepthUpdate(snapshotOf(SymbolId::BtcUsdt, 5, 1000));

    ASSERT_EQ(book.bidLevelCount(), 5u);
    ASSERT_EQ(book.askLevelCount(), 5u);
    EXPECT_EQ(book.bestBidPriceTicks(), 999);
    EXPECT_EQ(book.bestAskPriceTicks(), 1001);
    EXPECT_EQ(book.bidLevel(4).priceTicks, 995);
    EXPECT_EQ(book.askLevel(4).priceTicks, 1005);
}

TEST(BookIntegrity, ASnapshotReplacesWhatTheBookHeld)
{
    OrderBook book{ SymbolId::BtcUsdt };
    book.applyDepthUpdate(snapshotOf(SymbolId::BtcUsdt, 8, 5000));
    book.applyDepthUpdate(snapshotOf(SymbolId::BtcUsdt, 2, 1000));

    ASSERT_EQ(book.bidLevelCount(), 2u);
    ASSERT_EQ(book.askLevelCount(), 2u);
    EXPECT_EQ(book.bestBidPriceTicks(), 999);
    EXPECT_EQ(book.bestAskPriceTicks(), 1001);
}

TEST(BookIntegrity, DeltasApplyOnTopOfTheSnapshot)
{
    OrderBook book{ SymbolId::BtcUsdt };
    book.applyDepthUpdate(snapshotOf(SymbolId::BtcUsdt, 3, 1000));

    // Remove the best bid, improve the ask.
    DepthUpdate delta = deltaOf(SymbolId::BtcUsdt, 999, 0, 1000, 7);
    book.applyDepthUpdate(delta);

    EXPECT_EQ(book.bestBidPriceTicks(), 998);
    EXPECT_EQ(book.bestAskPriceTicks(), 1000);
    EXPECT_EQ(book.bestAskQuantityLots(), 7);
}

TEST(BookIntegrity, ASnapshotDeeperThanTheBookKeepsTheBestLevels)
{
    OrderBook book{ SymbolId::BtcUsdt };
    book.applyDepthUpdate(snapshotOf(SymbolId::BtcUsdt, 100, 100'000));

    ASSERT_EQ(book.bidLevelCount(), static_cast<uint32_t>(arbitrage::book::kMaxBookDepth));
    EXPECT_EQ(book.bestBidPriceTicks(), 99'999);
    EXPECT_EQ(book.bestAskPriceTicks(), 100'001);
    EXPECT_EQ(book.bidLevel(arbitrage::book::kMaxBookDepth - 1).priceTicks,
              99'999 - static_cast<int64_t>(arbitrage::book::kMaxBookDepth) + 1);
}

TEST(BookIntegrity, ADeltaWithMoreLevelsThanTheBookTracksStillKeepsTheBest)
{
    OrderBook book{ SymbolId::BtcUsdt };

    DepthUpdate big{};
    big.symbolId       = SymbolId::BtcUsdt;
    big.isSynchronized = 1u;
    big.bidLevelCount  = 120u;
    big.askLevelCount  = 120u;
    for (int i = 0; i < 120; ++i)
    {
        // Deliberately unsorted: the book must sort and evict, not trust order.
        big.bidLevels[i] = { 1000 - ((i * 37) % 120), 5 };
        big.askLevels[i] = { 2000 + ((i * 37) % 120), 5 };
    }
    book.applyDepthUpdate(big);

    ASSERT_EQ(book.bidLevelCount(), static_cast<uint32_t>(arbitrage::book::kMaxBookDepth));
    EXPECT_EQ(book.bestBidPriceTicks(), 1000);
    EXPECT_EQ(book.bestAskPriceTicks(), 2000);
    for (uint32_t i = 1; i < book.bidLevelCount(); ++i)
        EXPECT_GT(book.bidLevel(i - 1).priceTicks, book.bidLevel(i).priceTicks);
}

TEST(BookIntegrity, InvalidateEmptiesTheBookAndRefusesDeltasUntilSeeded)
{
    OrderBook book{ SymbolId::BtcUsdt };
    book.applyDepthUpdate(snapshotOf(SymbolId::BtcUsdt, 5, 1000));
    ASSERT_EQ(book.bidLevelCount(), 5u);

    book.applyDepthUpdate(invalidateOf(SymbolId::BtcUsdt));
    EXPECT_TRUE(book.isInvalidated());
    EXPECT_EQ(book.bidLevelCount(), 0u);
    EXPECT_EQ(book.askLevelCount(), 0u);
    EXPECT_EQ(book.bestBidPriceTicks(), 0);

    // A delta from before the loss would rebuild a book with no base.
    book.applyDepthUpdate(deltaOf(SymbolId::BtcUsdt, 999, 5, 1001, 5));
    EXPECT_EQ(book.bidLevelCount(), 0u);
    EXPECT_EQ(book.askLevelCount(), 0u);

    // The next snapshot brings it back.
    book.applyDepthUpdate(snapshotOf(SymbolId::BtcUsdt, 3, 2000));
    EXPECT_FALSE(book.isInvalidated());
    EXPECT_EQ(book.bestBidPriceTicks(), 1999);
    book.applyDepthUpdate(deltaOf(SymbolId::BtcUsdt, 2000 - 1, 9, 2001, 9));
    EXPECT_EQ(book.bestBidQuantityLots(), 9);
}

TEST(BookIntegrity, InvalidateAppliesEvenThoughItIsNotMarkedSynchronized)
{
    OrderBook book{ SymbolId::BtcUsdt };
    book.applyDepthUpdate(snapshotOf(SymbolId::BtcUsdt, 2, 1000));

    DepthUpdate marker = invalidateOf(SymbolId::BtcUsdt);
    ASSERT_EQ(marker.isSynchronized, 0u);
    book.applyDepthUpdate(marker);
    EXPECT_TRUE(book.isInvalidated());
}

TEST(BookIntegrity, AnUnsynchronisedSnapshotIsIgnored)
{
    OrderBook book{ SymbolId::BtcUsdt };
    DepthUpdate snapshot = snapshotOf(SymbolId::BtcUsdt, 3, 1000);
    snapshot.isSynchronized = 0u;
    book.applyDepthUpdate(snapshot);
    EXPECT_EQ(book.bidLevelCount(), 0u);
}

TEST(BookIntegrity, ResetClearsTheInvalidatedFlag)
{
    OrderBook book{ SymbolId::BtcUsdt };
    book.applyDepthUpdate(invalidateOf(SymbolId::BtcUsdt));
    ASSERT_TRUE(book.isInvalidated());
    book.reset();
    EXPECT_FALSE(book.isInvalidated());
}

// ===========================================================================
// ThreeSymbolBook / snapshot: the strategy gate
// ===========================================================================

namespace {

void seedAll(ThreeSymbolBook& book)
{
    book.applyDepthUpdate(snapshotOf(SymbolId::BtcUsdt, 3, 5'000'000));
    book.applyDepthUpdate(snapshotOf(SymbolId::EthUsdt, 3, 300'000));
    book.applyDepthUpdate(snapshotOf(SymbolId::EthBtc,  3, 65'000));
}

}  // namespace

TEST(BookGate, AllThreeSeededBooksAreSynchronised)
{
    ThreeSymbolBook book;
    seedAll(book);
    EXPECT_TRUE(captureFromBook(book).allSymbolsSynchronized);
}

TEST(BookGate, OneInvalidatedBookTakesTheWholeSnapshotOutOfService)
{
    ThreeSymbolBook book;
    seedAll(book);

    book.applyDepthUpdate(invalidateOf(SymbolId::EthUsdt));

    const auto snapshot = captureFromBook(book);
    EXPECT_FALSE(snapshot.allSymbolsSynchronized);
    // The other two books are intact: only the invalid symbol is withdrawn.
    EXPECT_GT(snapshot.btcUsdtBestBidPriceTicks, 0);
    EXPECT_EQ(snapshot.ethUsdtBestBidPriceTicks, 0);
}

TEST(BookGate, ReseedingTheSymbolPutsTheBooksBackInService)
{
    ThreeSymbolBook book;
    seedAll(book);
    book.applyDepthUpdate(invalidateOf(SymbolId::EthBtc));
    ASSERT_FALSE(captureFromBook(book).allSymbolsSynchronized);

    book.applyDepthUpdate(snapshotOf(SymbolId::EthBtc, 3, 65'000));
    EXPECT_TRUE(captureFromBook(book).allSymbolsSynchronized);
}

TEST(BookGate, InvalidatingEverySymbolMatchesAReconnect)
{
    ThreeSymbolBook book;
    seedAll(book);

    book.applyDepthUpdate(invalidateOf(SymbolId::BtcUsdt));
    book.applyDepthUpdate(invalidateOf(SymbolId::EthUsdt));
    book.applyDepthUpdate(invalidateOf(SymbolId::EthBtc));

    EXPECT_FALSE(captureFromBook(book).allSymbolsSynchronized);

    // Deltas that were still in flight cannot resurrect a half-built book.
    book.applyDepthUpdate(deltaOf(SymbolId::BtcUsdt, 4'999'999, 5, 5'000'001, 5));
    book.applyDepthUpdate(deltaOf(SymbolId::EthUsdt, 299'999, 5, 300'001, 5));
    book.applyDepthUpdate(deltaOf(SymbolId::EthBtc,  64'999, 5, 65'001, 5));
    EXPECT_FALSE(captureFromBook(book).allSymbolsSynchronized);
}

TEST(BookGate, AnEmptyNeverInvalidatedBookKeepsItsOldMeaning)
{
    ThreeSymbolBook book;
    EXPECT_FALSE(captureFromBook(book).allSymbolsSynchronized);
}
