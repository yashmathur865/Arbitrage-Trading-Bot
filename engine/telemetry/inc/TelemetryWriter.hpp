#pragma once

// TelemetryWriter.hpp — background thread that writes a JSON metrics snapshot
// to disk every second for the Python Streamlit dashboard (Phase P).
//
// Output file: /tmp/arbitrage_telemetry.json (or configured path).
// Written via a temp file + rename() so the Python reader never sees a partial
// write — the file is always a complete, valid JSON document.
//
// Data sources:
//   Engine          — market data counters, strategy counters, book snapshot
//   LiveBroker*     — broker counters, PnL, kill-switch state (nullable: sim mode)
//
// Thread safety: TelemetryWriter reads non-atomic counters from Engine and
// LiveBroker from a separate thread.  On x86_64, aligned 64-bit reads are
// atomic at the hardware level.  Occasional stale values are acceptable for
// a monitoring dashboard.
//
// Implementation in TelemetryWriter.cpp.

#include "core/inc/Engine.hpp"

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

// Forward declaration: avoids pulling the full broker stack into every consumer.
namespace arbitrage::broker { class LiveBroker; }
namespace arbitrage::broker { class ExecutionMetrics; }
namespace arbitrage::exchange { class ExchangeRulesGuard; }

namespace arbitrage::telemetry {

// ---------------------------------------------------------------------------
class TelemetryWriter
{
public:
    // broker may be nullptr (simulation mode — broker section is omitted).
    TelemetryWriter(const arbitrage::core::Engine& engine,
                    const arbitrage::broker::LiveBroker* broker,
                    std::string_view outputPath,
                    int              intervalMs = 1000);

    ~TelemetryWriter() noexcept;

    // Optional: report the exchange-rules gate (adds a "rules" section).  Call before start().
    void setRulesGuard(const arbitrage::exchange::ExchangeRulesGuard* guard) noexcept { rulesGuard_ = guard; }

    // Launch the background writer thread.
    void start() noexcept;

    // Signal the writer thread to stop and wait for it to join.
    void stop() noexcept;

private:
    const arbitrage::core::Engine&         engine_;
    const arbitrage::broker::LiveBroker*   broker_;
    const arbitrage::exchange::ExchangeRulesGuard* rulesGuard_{ nullptr };
    std::string                            outputPath_;
    std::string                            tempPath_;   // outputPath_ + ".tmp"
    int                                    intervalMs_;

    std::atomic<bool> shouldStop_{ false };
    std::thread       thread_{};

    void writeLoop() noexcept;
    void writeSnapshot() noexcept;
};

}  // namespace arbitrage::telemetry
