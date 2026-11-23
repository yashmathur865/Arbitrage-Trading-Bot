#pragma once

// GuardedShutdown.hpp — the mechanics of "the exchange's rules changed: stop safely".
//
// Sequence performed by the live binary when the rules guard trips:
//   1. the guard has already closed the gate: no NEW trade attempt is accepted;
//   2. waitForQuiescence(): let any in-flight attempt finish or unwind;
//   3. stop the engine, telemetry and broker;
//   4. cancel anything still open (belt and braces: the engine only sends MARKET orders);
//   5. writeRulesEvent(): leave a record for the supervisor and operator;
//   6. exit with exitCodeForTrip() so the supervisor restarts the process, which
//      re-fetches the rules and re-derives every scale from scratch.

#include "exchange/inc/ExchangeRulesGuard.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>

namespace arbitrage::core {

// Polls `isQuiescent` every `pollInterval` and returns true once it has held for
// `stablePolls` consecutive polls, false if `timeout` elapses first.  Requiring
// consecutive polls closes the instant between an attempt being popped from its queue
// and being counted as started.
[[nodiscard]] bool waitForQuiescence(
    const std::function<bool()>& isQuiescent,
    std::chrono::milliseconds    timeout,
    std::chrono::milliseconds    pollInterval = std::chrono::milliseconds(100),
    int                          stablePolls  = 3);

struct RulesEvent
{
    arbitrage::exchange::TripReason reason{ arbitrage::exchange::TripReason::None };
    std::string                     detail;
    int                             exitCode{ 0 };
    uint64_t                        fingerprint{ 0 };
    bool                            drained{ false };   // in-flight work finished before shutdown
    int64_t                         timestampMs{ 0 };
};

[[nodiscard]] std::string rulesEventToJson(const RulesEvent& event);

// Writes the event atomically (temporary file, then rename) so a reader never sees a
// partial file.  Returns false on any I/O failure.
[[nodiscard]] bool writeRulesEvent(const std::string& path, const RulesEvent& event);

// Event file the supervisor watches.
inline constexpr const char* kRulesEventPath = "/tmp/arbitrage_rules_event.json";

}  // namespace arbitrage::core
