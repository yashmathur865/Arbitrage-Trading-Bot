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
// One lifecycle owner: initialize before workers start; reinitialize only after shutdown.
void initializeHarness(std::string_view logOutputPath,
                       std::string_view recordingOutputDirectory);

// Stop/join all producers and finish component access before calling this.
// Drains queues, joins background threads, and destroys logger and recorder. Idempotent.
// Lifecycle calls and component access must not overlap; cached references become invalid.
void shutdownHarness() noexcept;

// ---------------------------------------------------------------------------
// Engine-wide named histograms
// ---------------------------------------------------------------------------

// Returns a reference to a process-wide LatencyHistogram identified by name.
// Creates the histogram on the first call for a given name.
// Concurrent lookup/insertion is synchronized. Cache the reference at startup:
// every lookup takes a mutex; creation allocates, existing-name lookup does not copy the name.
// Named histograms survive harness shutdown and remain valid until process teardown.
[[nodiscard]] LatencyHistogram& globalHistogram(std::string_view histogramName);

// ---------------------------------------------------------------------------
// Component accessors: valid between initialization and shutdown; misuse aborts in Release too.
// ---------------------------------------------------------------------------

[[nodiscard]] AsyncLogger&        getGlobalLogger()   noexcept;
[[nodiscard]] MarketDataRecorder& getGlobalRecorder() noexcept;

}  // namespace arbitrage::harness
