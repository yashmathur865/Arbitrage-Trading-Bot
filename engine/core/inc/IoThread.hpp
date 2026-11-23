#pragma once

// IoThread.hpp — the I/O thread that owns the Binance WebSocket connection.
//
// Responsibilities (all on a single pinned thread):
//   • Maintain the TLS + WebSocket connection to stream.binance.com.
//   • Receive combined-stream depth frames, tee each raw frame to MarketDataRecorder.
//   • Parse JSON → DepthUpdate (BinanceDepthParser).
//   • Run each update through the per-symbol sync state machine (BinanceBookSynchronizer).
//   • Push synchronized updates to the hot-thread SPSC ring.
//   • Fetch REST order-book snapshots on startup / after reconnect (cold path).
//   • Reconnect with exponential backoff on any network failure.
//
// Threading model:
//   start() / stop()    — called from the control/owner thread.
//   All other methods   — must only be called after stop() has returned.

#include "core/inc/DepthIngest.hpp"
#include "exchange/inc/BinanceBookSynchronizer.hpp"
#include "exchange/inc/BinanceDepthParser.hpp"
#include "exchange/inc/ExchangeRulesGuard.hpp"
#include "harness/Harness.hpp"
#include "network/inc/HttpRestClient.hpp"
#include "network/inc/TlsConnection.hpp"
#include "network/inc/WebSocketClient.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

namespace arbitrage::core {

class IoThread
{
public:
    using HotRing = arbitrage::harness::SpscRing<
        arbitrage::exchange::DepthUpdate, 4096u>;

    IoThread(HotRing&                                hotRing,
             arbitrage::harness::MarketDataRecorder& recorder,
             arbitrage::harness::AsyncLogger&        logger);

    ~IoThread();

    IoThread(const IoThread&)            = delete;
    IoThread& operator=(const IoThread&) = delete;

    // Starts the I/O thread and pins it to the given CPU core index.
    // Connects to Binance and begins receiving frames.
    void start(int cpuCoreIndex);

    // Signals the I/O thread to stop and waits for it to join.
    void stop() noexcept;

    // -----------------------------------------------------------------------
    // Telemetry — read after stop() only; not thread-safe during operation.
    // -----------------------------------------------------------------------

    // Latency from frame receipt (rdtsc) to ring push.
    [[nodiscard]] const arbitrage::harness::LatencyHistogram&
        receiveToRingHistogram() const noexcept;

    // Latency of simdjson JSON parse only (excludes network wait and ring push).
    [[nodiscard]] const arbitrage::harness::LatencyHistogram&
        jsonParseHistogram() const noexcept;

    [[nodiscard]] uint64_t totalFramesReceived() const noexcept;
    [[nodiscard]] uint64_t totalGapsDetected()   const noexcept;
    [[nodiscard]] uint64_t totalReconnects()      const noexcept;
    // Updates successfully parsed but dropped because the hot ring was full.
    [[nodiscard]] uint64_t totalDroppedFrames()   const noexcept;
    // Frames carrying more levels than a DepthUpdate holds (never applied).
    [[nodiscard]] uint64_t totalTruncatedFrames() const noexcept;
    // Frames whose price/quantity was finer than the active precision scale.
    [[nodiscard]] uint64_t totalPrecisionLossFrames() const noexcept;
    // Snapshots re-fetched because the first live frame did not splice.
    [[nodiscard]] uint64_t totalSnapshotRefetches() const noexcept;

    // Optional: reports exchange-side precision changes seen on the depth
    // stream to the rules guard.  Call before start().
    void setRulesGuard(arbitrage::exchange::ExchangeRulesGuard* guard) noexcept { rulesGuard_ = guard; }

    // Final latency values snapshotted at end of ioThreadLoop() before TLS cleanup.
    // Public so Engine::printSummary() can read them after joining the thread.
    int64_t finalReceiveP50Ns_{ 0 };
    int64_t finalReceiveP99Ns_{ 0 };
    int64_t finalReceiveP999Ns_{ 0 };
    int64_t finalParseP50Ns_{ 0 };
    int64_t finalParseP99Ns_{ 0 };
    int64_t finalParseP999Ns_{ 0 };

private:
    // Non-owning references injected at construction.
    HotRing&                                hotRing_;
    arbitrage::harness::MarketDataRecorder& recorder_;
    arbitrage::harness::AsyncLogger&        logger_;

    std::atomic<bool> stopRequested_{ false };
    std::thread       ioThread_;

    // Parser, per-symbol synchronizers and the integrity decisions (no heap).
    DepthIngest ingest_{};

    // Raw WebSocket frame receive buffer (re-used across calls).
    // alignas(64): cache-line aligned so the initial SIMD reads in simdjson
    // operate on an aligned address (the parser copies into its own buffer,
    // but a well-aligned source reduces any unaligned-load penalties).
    static constexpr std::size_t kRawFrameBufferSize = 16'384u;
    alignas(64) uint8_t rawFrameBuffer_[kRawFrameBufferSize];

    // Latency histograms.
    arbitrage::harness::LatencyHistogram receiveToRingHistogram_{ "io_receive_to_ring" };
    arbitrage::harness::LatencyHistogram jsonParseHistogram_{ "io_json_parse" };

    // Counters (written only from I/O thread; read after stop()).
    uint64_t totalFramesReceived_{ 0u };
    uint64_t totalGapsDetected_{ 0u };
    uint64_t totalReconnects_{ 0u };
    uint64_t totalDroppedFrames_{ 0u };
    uint64_t totalTruncatedFrames_{ 0u };
    uint64_t totalPrecisionLossFrames_{ 0u };
    uint64_t totalSnapshotRefetches_{ 0u };

    // Set when a ring push failed: forces the connection to be rebuilt so the
    // books are re-seeded from a snapshot instead of silently missing an update.
    bool ringOverflowed_{ false };

    // Not owned.  Receives precision-loss reports from the depth stream.
    arbitrage::exchange::ExchangeRulesGuard* rulesGuard_{ nullptr };

    // Inner loop.
    void ioThreadLoop() noexcept;

    // Connect TLS + WebSocket + subscribe + fetch REST snapshots.
    enum class ConnectResult : uint8_t
    {
        Ready,    // connected, every symbol seeded and synchronised
        Failed,   // could not connect / seed: tear down and retry with backoff
        Stopped,  // stopRequested_ fired
    };
    [[nodiscard]] ConnectResult connectAndSync(
        arbitrage::network::TlsConnection&   tlsConnection,
        arbitrage::network::WebSocketClient& wsClient) noexcept;

    // Fetch the REST order-book snapshot for one symbol, push it to the hot ring
    // as a Snapshot element, call onSnapshot() and push the spliced deltas that
    // follow it.  Returns false if the symbol could not be seeded (or on stop).
    [[nodiscard]] bool fetchAndApplySnapshot(arbitrage::exchange::SymbolId symbol) noexcept;

    // Pushes one element to the hot ring.  A full ring means the hot thread
    // missed an update, so the books can no longer be trusted: the drop is
    // counted and ringOverflowed_ forces a resynchronisation.
    [[nodiscard]] bool pushToHotRing(const arbitrage::exchange::DepthUpdate& update) noexcept;

    // Tells the hot thread that every book is no longer backed by the stream.
    // Blocks until the markers are in the ring (or stop is requested).
    void invalidateAllBooks() noexcept;

    // Sleeps for the given time but returns early once stop is requested, so
    // stop() never waits out a reconnect backoff.
    void interruptibleSleepMs(uint64_t milliseconds) noexcept;
};

}  // namespace arbitrage::core
