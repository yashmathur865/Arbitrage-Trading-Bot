#include "core/inc/IoThread.hpp"
#include "platform/inc/ThreadControl.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <span>

namespace arbitrage::core {

using namespace arbitrage::exchange;
using namespace arbitrage::harness;
using namespace arbitrage::network;
using namespace arbitrage::platform;

// ---------------------------------------------------------------------------
// Binance combined-stream parameters
// ---------------------------------------------------------------------------

static constexpr std::string_view kStreamHost     = "stream.binance.com";
static constexpr std::string_view kStreamPort     = "9443";
static constexpr std::string_view kStreamPath     =
    "/stream?streams=btcusdt@depth@100ms/ethusdt@depth@100ms/ethbtc@depth@100ms";
static constexpr std::string_view kStreamHostHeader = "stream.binance.com:9443";

static constexpr std::string_view kRestHost       = "api.binance.com";

static constexpr std::string_view kSubscribeMessage =
    R"({"method":"SUBSCRIBE","params":["btcusdt@depth@100ms","ethusdt@depth@100ms","ethbtc@depth@100ms"],"id":1})";

// Exponential backoff: 100 ms → 200 → 400 → … → capped at 10 000 ms.
static constexpr uint64_t kInitialReconnectDelayMs =   100u;
static constexpr uint64_t kMaxReconnectDelayMs     = 10'000u;

static const char* symbolName(SymbolId symbol) noexcept
{
    switch (symbol)
    {
    case SymbolId::BtcUsdt: return "BTCUSDT";
    case SymbolId::EthUsdt: return "ETHUSDT";
    case SymbolId::EthBtc:  return "ETHBTC";
    default:                return "";
    }
}

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

IoThread::IoThread(HotRing&        hotRing,
                   MarketDataRecorder& recorder,
                   AsyncLogger&        logger)
    : hotRing_  { hotRing  }
    , recorder_ { recorder }
    , logger_   { logger   }
{}

IoThread::~IoThread()
{
    stop();
}

// ---------------------------------------------------------------------------
// start / stop
// ---------------------------------------------------------------------------

void IoThread::start(int cpuCoreIndex)
{
    stopRequested_.store(false, std::memory_order_relaxed);

    ioThread_ = std::thread([this, cpuCoreIndex]() noexcept
    {
        // Pin to requested core so the hot loop runs cache-warm.
        const ThreadControlResult pinResult = pinCurrentThreadToCore(cpuCoreIndex);
        if (!pinResult.succeeded)
            logger_.logWarning("IoThread: core pinning failed — latency may have jitter");

        static_cast<void>(setCurrentThreadName("arbitrage/io"));

        ioThreadLoop();
    });
}

void IoThread::stop() noexcept
{
    if (!ioThread_.joinable())
        return;

    stopRequested_.store(true, std::memory_order_release);
    ioThread_.join();
}

// ---------------------------------------------------------------------------
// ioThreadLoop — outer loop handles connect/reconnect with backoff
// ---------------------------------------------------------------------------

void IoThread::ioThreadLoop() noexcept
{
    uint64_t reconnectDelayMs = kInitialReconnectDelayMs;

    // Nothing is backed by the stream yet: make that explicit to the hot thread.
    invalidateAllBooks();

    // One element reused for every frame: the parser writes every field the
    // consumers read, so there is no need to zero 4 KB per frame.
    DepthUpdate depthUpdate{};

    while (!stopRequested_.load(std::memory_order_relaxed))
    {
        // Construct fresh network objects for each connection attempt.
        TlsConnection   tlsConnection;
        WebSocketClient wsClient;

        const ConnectResult connectResult = connectAndSync(tlsConnection, wsClient);
        if (connectResult == ConnectResult::Stopped)
            break;

        // -----------------------------------------------------------------------
        // Main receive loop (skipped when the connection could not be seeded)
        // -----------------------------------------------------------------------
        if (connectResult == ConnectResult::Ready)
            reconnectDelayMs = kInitialReconnectDelayMs;

        while (connectResult == ConnectResult::Ready &&
               !stopRequested_.load(std::memory_order_relaxed))
        {
            const int bytesRead = wsClient.readNextTextFrame(
                rawFrameBuffer_, kRawFrameBufferSize);

            if (bytesRead == 0)
            {
                // Server sent a clean WebSocket CLOSE frame.
                logger_.logInfo("IoThread: server closed WebSocket cleanly");
                break;
            }
            if (bytesRead < 0)
            {
                if (!stopRequested_.load(std::memory_order_relaxed))
                    logger_.logWarning("IoThread: WebSocket read error — reconnecting");
                break;
            }

            ++totalFramesReceived_;

            const std::span<const uint8_t> frameBytes{
                rawFrameBuffer_, static_cast<std::size_t>(bytesRead)
            };

            // 1. Tee raw bytes to the market-data recorder (async ring push).
            recorder_.recordMessage(std::string_view{
                reinterpret_cast<const char*>(rawFrameBuffer_),
                static_cast<std::size_t>(bytesRead)
            });

            // 2. Stamp arrival time (before parse so we measure full pipe).
            const CpuTimestamp receiveTimestamp = readCurrentTimestamp();

            // 3. Parse JSON → DepthUpdate.
            const CpuTimestamp parseStart = readCurrentTimestamp();
            const ParseResult  parseResult = ingest_.parse(frameBytes, depthUpdate);
            jsonParseHistogram_.recordSample(
                convertToNanoseconds(parseStart, readCurrentTimestamp()));

            // 4. Integrity decision: forward, ignore, re-seed or rebuild.
            const DepthIngest::Outcome outcome =
                ingest_.admit(parseResult, receiveTimestamp.ticks, depthUpdate);

            bool rebuildConnection = false;
            switch (outcome.action)
            {
            case DepthIngest::Action::Ignore:
                continue;

            case DepthIngest::Action::ReconnectTruncated:
                // More changed levels than one element holds.  Applying part of
                // an update corrupts the book, so none of it is applied: the
                // connection is rebuilt and every book re-seeded from a snapshot.
                ++totalTruncatedFrames_;
                logger_.logWarning("IoThread: depth frame exceeds level capacity — resynchronising");
                rebuildConnection = true;
                break;

            case DepthIngest::Action::PrecisionLoss:
                // The exchange is quoting finer than the precision this process
                // was started with: every fixed-point value is now suspect.
                ++totalPrecisionLossFrames_;
                logger_.logError("IoThread: depth price/quantity finer than precision scale");
                if (rulesGuard_ != nullptr)
                    rulesGuard_->reportPrecisionLoss("depth stream");
                rebuildConnection = true;
                break;

            case DepthIngest::Action::ReconnectGap:
                ++totalGapsDetected_;
                logger_.logWarning("IoThread: sequence gap — reconnecting");
                rebuildConnection = true;
                break;

            case DepthIngest::Action::ReseedSymbol:
                // The first live frame did not splice onto the snapshot, so this
                // symbol would otherwise stall silently on a stale book.  Seed it
                // again from a fresh snapshot; the other symbols keep streaming.
                ++totalSnapshotRefetches_;
                logger_.logWarning("IoThread: snapshot did not splice — re-seeding symbol");
                rebuildConnection =
                    !fetchAndApplySnapshot(outcome.symbol) || ringOverflowed_;
                if (!rebuildConnection)
                    continue;
                break;

            case DepthIngest::Action::Forward:
                break;
            }

            if (rebuildConnection)
                break;  // outer loop will reconnect

            // 5. Push to hot-thread ring.  A failed push has already been counted
            //    and flagged; the books are re-seeded on the next connection.
            if (!pushToHotRing(depthUpdate)) [[unlikely]]
                break;

            // 6. Record end-to-end latency (receive → ring push).
            receiveToRingHistogram_.recordSample(
                convertToNanoseconds(receiveTimestamp, readCurrentTimestamp()));
        }

        // Tear down current connection.
        wsClient.close();
        tlsConnection.close();

        // Disconnect all synchronizers before the next connect attempt, and take
        // the books out of service: until they are seeded again they would be
        // frozen at the last update, which looks healthy and is not.
        ingest_.onDisconnected();
        ringOverflowed_ = false;
        invalidateAllBooks();

        if (!stopRequested_.load(std::memory_order_relaxed))
        {
            ++totalReconnects_;
            interruptibleSleepMs(reconnectDelayMs);
            reconnectDelayMs = std::min(reconnectDelayMs * 2u, kMaxReconnectDelayMs);
        }
    }

    // Capture the final percentiles for the engine summary.
    finalReceiveP50Ns_  = receiveToRingHistogram_.p50().nanoseconds;
    finalReceiveP99Ns_  = receiveToRingHistogram_.p99().nanoseconds;
    finalReceiveP999Ns_ = receiveToRingHistogram_.p999().nanoseconds;
    finalParseP50Ns_    = jsonParseHistogram_.p50().nanoseconds;
    finalParseP99Ns_    = jsonParseHistogram_.p99().nanoseconds;
    finalParseP999Ns_   = jsonParseHistogram_.p999().nanoseconds;
}

// ---------------------------------------------------------------------------
// connectAndSync
// ---------------------------------------------------------------------------

IoThread::ConnectResult IoThread::connectAndSync(TlsConnection&   tlsConnection,
                                                 WebSocketClient& wsClient) noexcept
{
    const auto failedOrStopped = [this]() noexcept {
        return stopRequested_.load(std::memory_order_relaxed)
            ? ConnectResult::Stopped : ConnectResult::Failed;
    };

    // 1. TLS connect.
    if (tlsConnection.connect(kStreamHost, kStreamPort) != TlsResult::Success)
    {
        if (!stopRequested_.load(std::memory_order_relaxed))
            logger_.logWarning("IoThread: TLS connect failed");
        return failedOrStopped();
    }

    // 2. WebSocket upgrade + subscribe to combined stream.
    if (wsClient.connect(tlsConnection, kStreamHostHeader, kStreamPath)
            != WebSocketResult::Success)
    {
        if (!stopRequested_.load(std::memory_order_relaxed))
            logger_.logWarning("IoThread: WebSocket handshake failed");
        return failedOrStopped();
    }

    // 3. Notify synchronizers — they transition to Buffering and clear their buffers.
    ingest_.onConnected();

    // 4. Fetch REST snapshots (synchronous, cold-path, ~200 ms × 3 symbols).
    //    During this time incoming WebSocket frames accumulate in the kernel socket
    //    buffer.  The synchronizers are in Buffering state and will process them
    //    via onUpdate() once the main receive loop resumes.
    //
    //    Each snapshot is pushed to the hot ring as a Snapshot element, so the
    //    book is seeded with the real resting liquidity rather than built from
    //    deltas alone.
    if (!fetchAndApplySnapshot(SymbolId::BtcUsdt) ||
        !fetchAndApplySnapshot(SymbolId::EthUsdt) ||
        !fetchAndApplySnapshot(SymbolId::EthBtc)  ||
        ringOverflowed_)
        return failedOrStopped();

    logger_.logInfo("IoThread: connected and synchronised");
    return ConnectResult::Ready;
}

// ---------------------------------------------------------------------------
// fetchAndApplySnapshot
// ---------------------------------------------------------------------------

bool IoThread::fetchAndApplySnapshot(SymbolId symbol) noexcept
{
    static constexpr int kMaxSnapshotRetries = 3;

    DepthUpdate snapshotUpdate{};

    for (int retryIndex = 0; retryIndex < kMaxSnapshotRetries; ++retryIndex)
    {
        if (stopRequested_) return false;

        // limit=100 costs the same REST weight as limit=20 and gives the book
        // its full tracked depth from the first moment.
        char pathBuffer[64];
        std::snprintf(pathBuffer, sizeof(pathBuffer),
                      "/api/v3/depth?symbol=%s&limit=100", symbolName(symbol));

        HttpRestClient restClient;
        const HttpResponse response = restClient.get(kRestHost, pathBuffer);

        if (response.statusCode != 200)
        {
            logger_.logWarning("IoThread: REST snapshot HTTP error — retrying");
            interruptibleSleepMs(200);
            continue;
        }

        const std::span<const uint8_t> body{
            reinterpret_cast<const uint8_t*>(response.body.data()), response.body.size() };

        const DepthIngest::SeedResult seedResult = ingest_.seed(symbol, body, snapshotUpdate);

        if (seedResult == DepthIngest::SeedResult::PrecisionLoss)
        {
            ++totalPrecisionLossFrames_;
            logger_.logError("IoThread: REST snapshot finer than precision scale");
            if (rulesGuard_ != nullptr)
                rulesGuard_->reportPrecisionLoss("depth snapshot");
            return false;  // retrying cannot make the exchange coarser
        }
        if (seedResult == DepthIngest::SeedResult::Retry)
        {
            logger_.logWarning("IoThread: snapshot unusable or stale — re-fetching REST");
            interruptibleSleepMs(200);
            continue;
        }

        // The snapshot goes first: it replaces whatever the book held, and the
        // spliced deltas (all newer than it) follow.
        snapshotUpdate.receiveTimestampTicks = readCurrentTimestamp().ticks;
        if (!pushToHotRing(snapshotUpdate))
            return false;

        DepthUpdate splicedUpdate{};
        while (ingest_.popSplicedUpdate(symbol, splicedUpdate))
        {
            if (!pushToHotRing(splicedUpdate))
                return false;
        }

        // Rate-limit REST calls: 200 ms between requests (Binance weight budget).
        interruptibleSleepMs(200);
        return !stopRequested_.load(std::memory_order_relaxed);
    }

    logger_.logError("IoThread: failed to synchronise snapshot after retries");
    return false;
}

// ---------------------------------------------------------------------------
// pushToHotRing / invalidateAllBooks / interruptibleSleepMs
// ---------------------------------------------------------------------------

bool IoThread::pushToHotRing(const DepthUpdate& update) noexcept
{
    if (hotRing_.tryPush(update)) [[likely]]
        return true;

    ++totalDroppedFrames_;
    ringOverflowed_ = true;
    logger_.logError("IoThread: hot ring full — update dropped, books will be re-seeded");
    return false;
}

void IoThread::invalidateAllBooks() noexcept
{
    static constexpr SymbolId kSymbols[] = {
        SymbolId::BtcUsdt, SymbolId::EthUsdt, SymbolId::EthBtc };

    DepthUpdate marker{};
    marker.kind           = DepthUpdateKind::Invalidate;
    marker.isSynchronized = 0u;
    marker.bidLevelCount  = 0u;
    marker.askLevelCount  = 0u;

    for (const SymbolId symbol : kSymbols)
    {
        marker.symbolId = symbol;
        marker.receiveTimestampTicks = readCurrentTimestamp().ticks;

        // The marker must not be lost: a book left standing would look healthy.
        // The hot thread drains the ring, so this only waits for room.
        while (!hotRing_.tryPush(marker))
        {
            if (stopRequested_.load(std::memory_order_relaxed))
                return;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
}

void IoThread::interruptibleSleepMs(uint64_t milliseconds) noexcept
{
    static constexpr uint64_t kSliceMs = 50u;
    while (milliseconds > 0u && !stopRequested_.load(std::memory_order_relaxed))
    {
        const uint64_t slice = std::min(milliseconds, kSliceMs);
        std::this_thread::sleep_for(std::chrono::milliseconds(slice));
        milliseconds -= slice;
    }
}

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------

const LatencyHistogram& IoThread::receiveToRingHistogram() const noexcept
{
    return receiveToRingHistogram_;
}

const LatencyHistogram& IoThread::jsonParseHistogram() const noexcept
{
    return jsonParseHistogram_;
}

uint64_t IoThread::totalFramesReceived() const noexcept
{
    return totalFramesReceived_;
}

uint64_t IoThread::totalGapsDetected() const noexcept
{
    return totalGapsDetected_;
}

uint64_t IoThread::totalReconnects() const noexcept
{
    return totalReconnects_;
}

uint64_t IoThread::totalDroppedFrames() const noexcept
{
    return totalDroppedFrames_;
}

uint64_t IoThread::totalTruncatedFrames() const noexcept
{
    return totalTruncatedFrames_;
}

uint64_t IoThread::totalPrecisionLossFrames() const noexcept
{
    return totalPrecisionLossFrames_;
}

uint64_t IoThread::totalSnapshotRefetches() const noexcept
{
    return totalSnapshotRefetches_;
}

}  // namespace arbitrage::core
