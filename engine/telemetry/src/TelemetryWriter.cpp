#include "telemetry/inc/TelemetryWriter.hpp"
#include "broker/inc/ExecutionMetrics.hpp"
#include "broker/inc/LiveBroker.hpp"
#include "exchange/inc/ExchangeRulesGuard.hpp"
#include "exchange/inc/PrecisionTable.hpp"
#include "platform/inc/ThreadControl.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>

namespace arbitrage::telemetry {

using namespace arbitrage::platform;
using namespace arbitrage::broker;

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

TelemetryWriter::TelemetryWriter(
    const arbitrage::core::Engine&       engine,
    const arbitrage::broker::LiveBroker* broker,
    std::string_view                     outputPath,
    int                                  intervalMs)
    : engine_{ engine }
    , broker_{ broker }
    , outputPath_{ outputPath }
    , tempPath_{ std::string{ outputPath } + ".tmp" }
    , intervalMs_{ intervalMs }
{}

TelemetryWriter::~TelemetryWriter() noexcept
{
    stop();
}

// ---------------------------------------------------------------------------
// start / stop
// ---------------------------------------------------------------------------

void TelemetryWriter::start() noexcept
{
    shouldStop_.store(false, std::memory_order_relaxed);
    thread_ = std::thread([this]() noexcept
    {
        static_cast<void>(setCurrentThreadName("arbitrage/telemetry"));
        writeLoop();
    });
}

void TelemetryWriter::stop() noexcept
{
    if (!thread_.joinable())
        return;
    shouldStop_.store(true, std::memory_order_release);
    thread_.join();
}

// ---------------------------------------------------------------------------
// writeLoop
// ---------------------------------------------------------------------------

void TelemetryWriter::writeLoop() noexcept
{
    while (!shouldStop_.load(std::memory_order_relaxed))
    {
        writeSnapshot();
        std::this_thread::sleep_for(std::chrono::milliseconds(intervalMs_));
    }
}

// ---------------------------------------------------------------------------
// writeSnapshot — build and atomically write the JSON document
// ---------------------------------------------------------------------------

void TelemetryWriter::writeSnapshot() noexcept
{
    // Use milliseconds since epoch for the timestamp.
    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();

    // Read metrics from Engine (best-effort, may be slightly stale).
    const auto snapshot = engine_.latestCrossRateSnapshot();

    const uint64_t framesReceived      = engine_.totalFramesReceived();
    const uint64_t gapsDetected        = engine_.totalGapsDetected();
    const uint64_t reconnects          = engine_.totalReconnects();
    const uint64_t ringDrops           = engine_.totalDroppedFrames();
    const uint64_t opportunitiesTotal  = engine_.totalOpportunitiesDetected();
    const uint64_t opportunitiesA      = engine_.totalOpportunitiesDirectionA();
    const uint64_t opportunitiesB      = engine_.totalOpportunitiesDirectionB();
    const int64_t  maxProfitBps        = engine_.maximumNetProfitBasisPoints();

    // Convert price ticks to doubles for readability (display only).
    const auto& scales = arbitrage::exchange::precision();
    const double usdtScale = static_cast<double>(scales.usdt);
    const double btcBid = static_cast<double>(snapshot.btcUsdtBestBidPriceTicks) / usdtScale;
    const double btcAsk = static_cast<double>(snapshot.btcUsdtBestAskPriceTicks) / usdtScale;
    const double ethBid = static_cast<double>(snapshot.ethUsdtBestBidPriceTicks) / usdtScale;
    const double ethAsk = static_cast<double>(snapshot.ethUsdtBestAskPriceTicks) / usdtScale;
    const double ethBtcScale = static_cast<double>(scales.ethBtcPrice);
    const double ethBtcBid = static_cast<double>(snapshot.ethBtcBestBidPriceTicks) / ethBtcScale;
    const double ethBtcAsk = static_cast<double>(snapshot.ethBtcBestAskPriceTicks) / ethBtcScale;

    // Write to temp file, then rename (atomic on Linux).
    std::FILE* file = std::fopen(tempPath_.c_str(), "w");
    if (file == nullptr)
        return;

    std::fprintf(file,
        "{\n"
        "  \"timestamp_ms\": %lld,\n"
        "  \"market_data\": {\n"
        "    \"frames_received\": %llu,\n"
        "    \"gaps_detected\": %llu,\n"
        "    \"reconnects\": %llu,\n"
        "    \"ring_drops\": %llu,\n"
        "    \"synchronized\": %s\n"
        "  },\n"
        "  \"book\": {\n"
        "    \"btcusdt_bid\": %.2f,\n"
        "    \"btcusdt_ask\": %.2f,\n"
        "    \"ethusdt_bid\": %.2f,\n"
        "    \"ethusdt_ask\": %.2f,\n"
        "    \"ethbtc_bid\": %.6f,\n"
        "    \"ethbtc_ask\": %.6f\n"
        "  },\n"
        "  \"strategy\": {\n"
        "    \"opportunities_detected\": %llu,\n"
        "    \"opportunities_direction_a\": %llu,\n"
        "    \"opportunities_direction_b\": %llu,\n"
        "    \"max_net_profit_bps\": %lld\n"
        "  }",
        static_cast<long long>(nowMs),
        static_cast<unsigned long long>(framesReceived),
        static_cast<unsigned long long>(gapsDetected),
        static_cast<unsigned long long>(reconnects),
        static_cast<unsigned long long>(ringDrops),
        snapshot.allSymbolsSynchronized ? "true" : "false",
        btcBid, btcAsk,
        ethBid, ethAsk,
        ethBtcBid, ethBtcAsk,
        static_cast<unsigned long long>(opportunitiesTotal),
        static_cast<unsigned long long>(opportunitiesA),
        static_cast<unsigned long long>(opportunitiesB),
        static_cast<long long>(maxProfitBps));

    // Broker section (only when a LiveBroker is attached).
    if (broker_ != nullptr)
    {
        const ExecutionSummary execSummary = broker_->executionMetrics().snapshotSummary();
        std::fprintf(file,
            ",\n"
            "  \"broker\": {\n"
            "    \"trades_attempted\": %llu,\n"
            "    \"trades_completed\": %llu,\n"
            "    \"trades_unwound\": %llu,\n"
            "    \"trades_aborted\": %llu,\n"
            "    \"realized_pnl_usdt\": %.2f,\n"
            "    \"kill_switch_triggered\": %s\n"
            "  },\n"
            "  \"execution\": {\n"
            "    \"signal_to_fill_avg_us\": %.1f,\n"
            "    \"signal_to_fill_min_us\": %llu,\n"
            "    \"signal_to_fill_max_us\": %llu,\n"
            "    \"avg_slippage_bps\": %lld\n"
            "  }",
            static_cast<unsigned long long>(broker_->totalTradesAttempted()),
            static_cast<unsigned long long>(broker_->totalTradesCompleted()),
            static_cast<unsigned long long>(broker_->totalTradesUnwound()),
            static_cast<unsigned long long>(broker_->totalTradesAborted()),
            static_cast<double>(broker_->realizedPnlUsdtTicks()) / usdtScale,
            broker_->killSwitch().isTriggered() ? "true" : "false",
            execSummary.avgSignalToFillUs,
            static_cast<unsigned long long>(execSummary.minSignalToFillUs),
            static_cast<unsigned long long>(execSummary.maxSignalToFillUs),
            static_cast<long long>(execSummary.avgSlippageBps));
    }

    // Exchange-rules gate (only when a guard is attached).
    if (rulesGuard_ != nullptr)
    {
        const auto& guard = *rulesGuard_;
        std::fprintf(file,
            ",\n"
            "  \"rules\": {\n"
            "    \"trading_allowed\": %s,\n"
            "    \"tripped\": %s,\n"
            "    \"trip_reason\": \"%s\",\n"
            "    \"seconds_since_verified\": %lld,\n"
            "    \"verifications\": %llu,\n"
            "    \"precision_loss_events\": %llu,\n"
            "    \"filter_rejections\": %llu\n"
            "  }",
            guard.isTradingAllowed() ? "true" : "false",
            guard.isTripped() ? "true" : "false",
            arbitrage::exchange::tripReasonToString(guard.tripReason()),
            static_cast<long long>(guard.secondsSinceVerified()),
            static_cast<unsigned long long>(guard.verificationCount()),
            static_cast<unsigned long long>(guard.precisionLossCount()),
            static_cast<unsigned long long>(guard.filterRejectionCount()));
    }

    std::fputs("\n}\n", file);
    std::fclose(file);

    // Atomic rename: reader always sees a complete file.
    ::rename(tempPath_.c_str(), outputPath_.c_str());
}

}  // namespace arbitrage::telemetry
