// RulesGuardValidation.cpp — end-to-end proof of the "rules changed -> stop safely" path
// against the REAL exchange, without needing trading credentials.
//
// What it does:
//   1. Builds a guard whose venue fetches the live exchangeInfo (public endpoint).
//   2. initialize(): verifies the real rules and installs the precision table.
//   3. Runs the monitor for a few verification cycles: the real rules must NOT trip it.
//   4. Simulates the exchange changing a rule (a venue wrapper that rewrites one stepSize
//      in the live response), and measures how long the guard takes to trip.
//   5. Runs the real shutdown helpers (drain wait + event file) and exits with the exact
//      code live_validation would return.
//
// Usage:  ./rules_guard_validation [host]     (default: data-api.binance.vision)
// Exit:   0 means every check passed and it is printing the code a real trip returns
//         (75), so the supervisor test can launch it exactly like the real engine.
//         Pass --expect-trip to exit with that code (75) after a passing run.

#include "core/inc/GuardedShutdown.hpp"
#include "exchange/inc/BinanceRulesVenue.hpp"
#include "exchange/inc/ExchangeRulesGuard.hpp"
#include "exchange/inc/PrecisionTable.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>

using namespace arbitrage::exchange;
using namespace std::chrono_literals;

namespace {

int gFailures = 0;

void check(bool ok, const char* what)
{
    std::printf("  [%s] %s\n", ok ? " OK " : "FAIL", what);
    if (!ok)
        ++gFailures;
}

// Rewrites the first LOT_SIZE stepSize in a live response: a believable rule change.
std::string withChangedStep(std::string body)
{
    const std::string marker = "\"stepSize\":\"";
    const std::size_t lot    = body.find("\"filterType\":\"LOT_SIZE\"");
    const std::size_t step   = (lot == std::string::npos) ? lot : body.find(marker, lot);
    if (step != std::string::npos)
    {
        const std::size_t valueStart = step + marker.size();
        const std::size_t valueEnd   = body.find('"', valueStart);
        body.replace(valueStart, valueEnd - valueStart, "0.12345000");
    }
    return body;
}

}  // namespace

int main(int argc, char** argv) noexcept
{
    const char* host       = "data-api.binance.vision";
    bool        expectTrip = false;
    for (int index = 1; index < argc; ++index)
    {
        if (std::strcmp(argv[index], "--expect-trip") == 0)
            expectTrip = true;
        else
            host = argv[index];
    }

    std::printf("[rules_guard_validation] exchange host: %s\n", host);

    // The wrapper forwards to the real endpoint, and can rewrite a rule on demand.
    auto simulateChange = std::make_shared<std::atomic<bool>>(false);
    RulesVenue real = makeBinanceRulesVenue("live", host, 8'000);

    RulesVenue venue;
    venue.name  = "live";
    venue.fetch = [real, simulateChange]() -> std::string {
        std::string body = real.fetch();
        if (!body.empty() && simulateChange->load())
            body = withChangedStep(std::move(body));
        return body;
    };

    RulesGuardConfig config;
    config.refreshIntervalMs = 500;
    config.confirmDelayMs    = 300;
    config.startupAttempts   = 2;
    config.startupRetryDelayMs = 500;
    ExchangeRulesGuard guard{ venue, RulesVenue{}, config };

    // --- 1. startup -------------------------------------------------------
    std::puts("\n1. Startup against the live exchange");
    const StartupResult startup = guard.initialize();
    if (startup == StartupResult::Unavailable)
    {
        std::puts("  exchange not reachable from here: cannot validate (exit 76)");
        return kExitRulesUnavailable;
    }
    check(startup == StartupResult::Ready, "live rules verified and precision table installed");
    check(isPrecisionInstalled(), "process precision table installed");
    check(guard.isTradingAllowed(), "gate open after verification");
    check(precision() == kLegacyPrecision,
          "live exchange derives exactly the engine's historical scales");
    for (const SymbolId symbol : { SymbolId::BtcUsdt, SymbolId::EthUsdt, SymbolId::EthBtc })
        check(guard.rules().limitsFor(symbol).valid, "order limits derived for a symbol");

    // --- 2. the real rules must not trip it -------------------------------
    std::puts("\n2. Monitoring the real, unchanged rules");
    guard.startMonitor();
    const uint64_t before = guard.verificationCount();

    // A real fetch is ~0.8 s here (mostly the TLS handshake), so wait for the
    // verifications to happen instead of assuming how many fit in a fixed window.
    const auto monitorDeadline = std::chrono::steady_clock::now() + 20s;
    while (guard.verificationCount() < before + 2 && std::chrono::steady_clock::now() < monitorDeadline)
        std::this_thread::sleep_for(50ms);
    check(guard.verificationCount() >= before + 2, "re-verified repeatedly");
    check(!guard.isTripped(), "no trip on unchanged live rules");
    check(guard.isTradingAllowed(), "gate still open");

    // --- 3. a rule changes -----------------------------------------------
    std::puts("\n3. The exchange changes a rule (simulated on the live response)");
    const auto changedAt = std::chrono::steady_clock::now();
    simulateChange->store(true);

    const auto deadline = changedAt + 15s;
    while (!guard.isTripped() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(10ms);
    const auto detectMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - changedAt).count();

    check(guard.isTripped(), "guard tripped");
    check(guard.tripReason() == TripReason::RulesChanged, "reason is RulesChanged");
    check(!guard.isTradingAllowed(), "gate closed: no new trades");
    check(detectMs < 5'000, "detected within 5 seconds of the change");
    std::printf("  detected after %lld ms: %s\n", static_cast<long long>(detectMs), guard.tripDetail().c_str());

    // --- 4. guarded shutdown helpers -------------------------------------
    std::puts("\n4. Guarded shutdown");
    std::atomic<int> inFlight{ 3 };   // pretend an attempt is finishing
    std::thread worker([&] {
        while (inFlight.load() > 0)
        {
            std::this_thread::sleep_for(60ms);
            inFlight.fetch_sub(1);
        }
    });
    const bool drained = arbitrage::core::waitForQuiescence(
        [&] { return inFlight.load() == 0; }, 5s, 20ms, 3);
    worker.join();
    check(drained, "in-flight work drained before stopping");

    guard.stopMonitor();

    arbitrage::core::RulesEvent event;
    event.reason      = guard.tripReason();
    event.detail      = guard.tripDetail();
    event.exitCode    = exitCodeForTrip(event.reason);
    event.fingerprint = guard.baselineFingerprint();
    event.drained     = drained;
    event.timestampMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    check(arbitrage::core::writeRulesEvent(arbitrage::core::kRulesEventPath, event),
          "rules event file written");
    check(event.exitCode == kExitRulesChanged, "exit code tells the supervisor to restart (75)");

    std::printf("\n[rules_guard_validation] %s\n", gFailures == 0 ? "ALL CHECKS PASSED" : "CHECKS FAILED");
    if (gFailures != 0)
        return 2;
    return expectTrip ? event.exitCode : 0;
}
