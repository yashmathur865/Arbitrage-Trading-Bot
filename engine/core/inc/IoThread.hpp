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

#include "exchange/inc/BinanceBookSynchronizer.hpp"
#include "exchange/inc/BinanceDepthParser.hpp"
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

    // Per-symbol state (one instance per symbol, no heap allocation).
    arbitrage::exchange::BinanceDepthParser  parser_{};
    arbitrage::exchange::BinanceBookSynchronizer btcUsdtSynchronizer_{
        arbitrage::exchange::SymbolId::BtcUsdt };
    arbitrage::exchange::BinanceBookSynchronizer ethUsdtSynchronizer_{
        arbitrage::exchange::SymbolId::EthUsdt };
    arbitrage::exchange::BinanceBookSynchronizer ethBtcSynchronizer_{
        arbitrage::exchange::SymbolId::EthBtc  };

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

    // Inner loop.
    void ioThreadLoop() noexcept;

    // Connect TLS + WebSocket + subscribe + fetch REST snapshots.
    // Returns true on success, false if stopRequested_ fired.
    [[nodiscard]] bool connectAndSync(
        arbitrage::network::TlsConnection&   tlsConnection,
        arbitrage::network::WebSocketClient& wsClient) noexcept;

    // Fetch the REST order-book snapshot for one symbol and call onSnapshot().
    void fetchAndApplySnapshot(
        const char*                                      symbolName,
        arbitrage::exchange::BinanceBookSynchronizer&   synchronizer) noexcept;

    // Look up the per-symbol synchronizer by SymbolId.
    [[nodiscard]] arbitrage::exchange::BinanceBookSynchronizer&
        synchronizerForSymbol(arbitrage::exchange::SymbolId symbol) noexcept;
};

}  // namespace arbitrage::core
