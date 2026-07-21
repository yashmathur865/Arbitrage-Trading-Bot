#pragma once

// Harness.hpp — single-include facade for the entire Phase 0 measurement harness.
//
// Every other phase includes ONLY this header:
//   #include "harness/Harness.hpp"
//
// This gives access to every harness and platform component:
//   CpuClock, SpscRing, LatencyHistogram, LatencyProbe, LogRecord,
//   AsyncLogger, RawMessageRecord, MarketDataRecorder, and ThreadControl.
//
// The global functions below provide a one-call lifecycle for the shared,
// engine-wide logger, recorder, and named histograms.

#include "harness/inc/AsyncLogger.hpp"
#include "harness/inc/CpuClock.hpp"
#include "harness/inc/LatencyHistogram.hpp"
#include "harness/inc/LatencyProbe.hpp"
#include "harness/inc/LogRecord.hpp"
#include "harness/inc/MarketDataRecorder.hpp"
#include "harness/inc/RawMessageRecord.hpp"
#include "harness/inc/SpscRing.hpp"
#include "platform/inc/ThreadControl.hpp"

#include <string_view>

namespace arbitrage::harness {

// ---------------------------------------------------------------------------
// Engine-wide harness lifecycle
// ---------------------------------------------------------------------------

// Calibrates the CPU clock, opens the log file, opens the recording file, and
// starts both background threads.
// Call exactly once at engine startup before any hot-path code runs.
void initializeHarness(std::string_view logOutputPath,
                       std::string_view recordingOutputDirectory);

// Drains both rings, closes both files, and joins both background threads.
// Call once at engine shutdown.  Idempotent.
void shutdownHarness() noexcept;

// ---------------------------------------------------------------------------
// Engine-wide named histograms
// ---------------------------------------------------------------------------

// Returns a reference to a process-wide LatencyHistogram identified by name.
// Creates the histogram on the first call for a given name.
// Intended for startup use — not safe to call concurrently for the same name.
[[nodiscard]] LatencyHistogram& globalHistogram(std::string_view histogramName);

// ---------------------------------------------------------------------------
// Engine-wide component accessors (valid after initializeHarness())
// ---------------------------------------------------------------------------

[[nodiscard]] AsyncLogger&        getGlobalLogger()   noexcept;
[[nodiscard]] MarketDataRecorder& getGlobalRecorder() noexcept;

}  // namespace arbitrage::harness
