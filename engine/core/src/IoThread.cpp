#include "core/inc/IoThread.hpp"
#include "platform/inc/ThreadControl.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>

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

    while (!stopRequested_.load(std::memory_order_relaxed))
    {
        // Construct fresh network objects for each connection attempt.
        TlsConnection   tlsConnection;
        WebSocketClient wsClient;

        if (!connectAndSync(tlsConnection, wsClient))
            break;  // stopRequested

        // -----------------------------------------------------------------------
        // Main receive loop
        // -----------------------------------------------------------------------
        while (!stopRequested_.load(std::memory_order_relaxed))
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
            DepthUpdate depthUpdate{};
            const CpuTimestamp parseStart = readCurrentTimestamp();
            const ParseResult  parseResult = parser_.parseFrame(frameBytes, depthUpdate);
            jsonParseHistogram_.recordSample(
                convertToNanoseconds(parseStart, readCurrentTimestamp()));

            if (parseResult == ParseResult::InvalidJson ||
                parseResult == ParseResult::UnknownSymbol ||
                parseResult == ParseResult::UnexpectedFormat)
                continue;

            depthUpdate.receiveTimestampTicks = receiveTimestamp.ticks;

            // 4. Sync state machine.
            BinanceBookSynchronizer& synchronizer =
                synchronizerForSymbol(depthUpdate.symbolId);

            const bool shouldForward = synchronizer.onUpdate(depthUpdate);

            if (synchronizer.syncState() == SyncState::GapDetected)
            {
                ++totalGapsDetected_;
                logger_.logWarning("IoThread: sequence gap — reconnecting");
                synchronizer.onDisconnected();
                break;  // outer loop will reconnect
            }

            if (!shouldForward)
                continue;

            // 5. Push to hot-thread ring.
            // If the hot thread has fallen behind and the ring is full, count the drop
            // and log a warning rather than silently discarding the update.
            if (!hotRing_.tryPush(depthUpdate)) [[unlikely]]
            {
                ++totalDroppedFrames_;
                logger_.logWarning("IoThread: hot ring full — DepthUpdate dropped");
            }

            // 6. Record end-to-end latency (receive → ring push).
            receiveToRingHistogram_.recordSample(
                convertToNanoseconds(receiveTimestamp, readCurrentTimestamp()));
        }

        // Tear down current connection.
        wsClient.close();
        tlsConnection.close();

        // Disconnect all synchronizers before the next connect attempt.
        btcUsdtSynchronizer_.onDisconnected();
        ethUsdtSynchronizer_.onDisconnected();
        ethBtcSynchronizer_.onDisconnected();

        if (!stopRequested_.load(std::memory_order_relaxed))
        {
            ++totalReconnects_;
            std::this_thread::sleep_for(
                std::chrono::milliseconds(reconnectDelayMs));
            reconnectDelayMs = std::min(reconnectDelayMs * 2u, kMaxReconnectDelayMs);
        }
    }

    // Capture histogram snapshots BEFORE the thread exits and TLS is freed.
    // After join(), TLS is destroyed and p50()/p99() would return 0 (freed memory).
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

bool IoThread::connectAndSync(TlsConnection&   tlsConnection,
                               WebSocketClient& wsClient) noexcept
{
    // 1. TLS connect.
    if (tlsConnection.connect(kStreamHost, kStreamPort) != TlsResult::Success)
    {
        if (!stopRequested_.load(std::memory_order_relaxed))
            logger_.logWarning("IoThread: TLS connect failed");
        return !stopRequested_.load(std::memory_order_relaxed);
    }

    // 2. WebSocket upgrade + subscribe to combined stream.
    if (wsClient.connect(tlsConnection, kStreamHostHeader, kStreamPath)
            != WebSocketResult::Success)
    {
        if (!stopRequested_.load(std::memory_order_relaxed))
            logger_.logWarning("IoThread: WebSocket handshake failed");
        return !stopRequested_.load(std::memory_order_relaxed);
    }

    // 3. Notify synchronizers — they transition to Buffering and clear their buffers.
    btcUsdtSynchronizer_.onConnected();
    ethUsdtSynchronizer_.onConnected();
    ethBtcSynchronizer_.onConnected();

    // 4. Fetch REST snapshots (synchronous, cold-path, ~200 ms × 3 symbols).
    //    During this time incoming WebSocket frames accumulate in the kernel socket
    //    buffer.  The synchronizers are in Buffering state and will process them
    //    via onUpdate() once the main receive loop resumes.
    //
    //    Since no onUpdate() calls happen here, the synchronizer buffers remain
    //    empty at onSnapshot() time.  onSnapshot() sets lastFinalUpdateId to
    //    snapshotLastUpdateId; the first live frame (U == snapshotLastUpdateId+1)
    //    is accepted immediately.
    fetchAndApplySnapshot("BTCUSDT", btcUsdtSynchronizer_);
    if (stopRequested_) return false;

    fetchAndApplySnapshot("ETHUSDT", ethUsdtSynchronizer_);
    if (stopRequested_) return false;

    fetchAndApplySnapshot("ETHBTC", ethBtcSynchronizer_);
    if (stopRequested_) return false;

    logger_.logInfo("IoThread: connected and synchronised");
    return true;
}

// ---------------------------------------------------------------------------
// fetchAndApplySnapshot
// ---------------------------------------------------------------------------

void IoThread::fetchAndApplySnapshot(
    const char*                       symbolName,
    BinanceBookSynchronizer&          synchronizer) noexcept
{
    static constexpr int kMaxSnapshotRetries = 3;

    for (int retryIndex = 0; retryIndex < kMaxSnapshotRetries; ++retryIndex)
    {
        if (stopRequested_) return;

        char pathBuffer[64];
        std::snprintf(pathBuffer, sizeof(pathBuffer),
                      "/api/v3/depth?symbol=%s&limit=20", symbolName);

        HttpRestClient restClient;
        const HttpResponse response = restClient.get(kRestHost, pathBuffer);

        if (response.statusCode != 200)
        {
            logger_.logWarning("IoThread: REST snapshot HTTP error — retrying");
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }

        // Extract "lastUpdateId" from the response body with a simple scan
        // (no simdjson — this is a cold-path operation on a small response).
        static constexpr std::string_view kLastUpdateIdKey = "\"lastUpdateId\":";
        const std::size_t markerPosition =
            response.body.find(kLastUpdateIdKey);

        if (markerPosition == std::string::npos)
        {
            logger_.logWarning("IoThread: lastUpdateId missing in REST response");
            continue;
        }

        const std::size_t valueStart = markerPosition + kLastUpdateIdKey.size();
        uint64_t lastUpdateId = 0u;

        for (std::size_t charIndex = valueStart;
             charIndex < response.body.size(); ++charIndex)
        {
            const char digit = response.body[charIndex];
            if (digit < '0' || digit > '9') break;
            lastUpdateId = lastUpdateId * 10u +
                           static_cast<uint64_t>(digit - '0');
        }

        if (lastUpdateId == 0u)
        {
            // Parsing produced 0 — either no digits were found or the response
            // was malformed.  A snapshot with lastUpdateId=0 would corrupt the
            // book; retry with a fresh request.
            logger_.logWarning("IoThread: REST snapshot lastUpdateId is 0 — retrying");
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }

        synchronizer.onSnapshot(lastUpdateId);

        if (synchronizer.syncState() == SyncState::SnapshotStale)
        {
            logger_.logWarning("IoThread: snapshot stale, re-fetching REST");
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;  // retry with a fresh REST call
        }

        // Drain any buffered updates that were validated during the splice.
        DepthUpdate splicedUpdate{};
        while (synchronizer.popSplicedUpdate(splicedUpdate))
            static_cast<void>(hotRing_.tryPush(splicedUpdate));

        // Rate-limit REST calls: 200 ms between requests (Binance weight budget).
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        return;
    }

    logger_.logError("IoThread: failed to synchronise snapshot after retries");
}

// ---------------------------------------------------------------------------
// synchronizerForSymbol
// ---------------------------------------------------------------------------

BinanceBookSynchronizer& IoThread::synchronizerForSymbol(SymbolId symbol) noexcept
{
    switch (symbol)
    {
    case SymbolId::BtcUsdt: return btcUsdtSynchronizer_;
    case SymbolId::EthUsdt: return ethUsdtSynchronizer_;
    case SymbolId::EthBtc:  return ethBtcSynchronizer_;
    default:                return btcUsdtSynchronizer_;  // unreachable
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

}  // namespace arbitrage::core
