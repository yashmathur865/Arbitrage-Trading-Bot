// LiveValidation.cpp — Phase 5.10 end-to-end validation binary.
//
// Connects the full engine pipeline (IoThread → HotThread → LiveBroker → OrderIoThread)
// against the Binance WebSocket market-data stream (mainnet, read-only) while sending
// orders to either the testnet or mainnet REST API.
//
// Usage:
//   ./live_validation [config_path] [duration_seconds]
//
// Defaults:
//   config_path      : /tmp/binance_testnet_config.json
//   duration_seconds : 60 when omitted; 0 means run until stopped (the watchdog's mode)
//
// Exit codes (the supervisor relies on these):
//   0   clean stop (duration elapsed, SIGINT/SIGTERM, or no credentials)
//   1   refused to run (mainnet not explicitly allowed)
//   75  exchange rules changed (or could not be trusted): drained, stopped, restart me
//   76  exchange rules could not be verified at startup / for too long: retry later
//   78  exchange rules cannot be represented or traded: do NOT restart blindly
//
// Config file format (JSON):
//   { "apiKey": "YOUR_TESTNET_KEY", "apiSecret": "YOUR_TESTNET_SECRET", "useTestnet": true }
//
// The binary exits 0 (success) when at least one complete trade cycle was
// attempted.  It exits 0 with a "no credentials" message if the config file
// does not exist — allowing this to be run in CI without failing the build.
//
// Safety:
//   • Refuses to connect to mainnet (useTestnet == false) unless the
//     environment variable ARBITRAGE_ALLOW_MAINNET=1 is explicitly set.
//   • KillSwitch limits: max 0.1 BTC and 1 ETH exposure; $100 drawdown.
//   • OrderIoThread is pinned to core 6 (separate physical core from hot thread).

#include "broker/inc/BinanceAuthenticator.hpp"
#include "broker/inc/KillSwitch.hpp"
#include "broker/inc/LiveBroker.hpp"
#include "config/inc/EngineJsonConfig.hpp"
#include "core/inc/Engine.hpp"
#include "core/inc/GuardedShutdown.hpp"
#include "exchange/inc/BinanceRulesVenue.hpp"
#include "exchange/inc/ExchangeRulesGuard.hpp"
#include "exchange/inc/PrecisionTable.hpp"
#include "telemetry/inc/TelemetryWriter.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <csignal>
#include <thread>

// ---------------------------------------------------------------------------
// Global stop flag for the duration timer.
// ---------------------------------------------------------------------------
static std::atomic<bool> gValidationStop{ false };

static void handleValidationStop(int) noexcept
{
    gValidationStop.store(true, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// printUsage
// ---------------------------------------------------------------------------
static void printUsage() noexcept
{
    std::puts(
        "\nLiveValidation — Phase 5.10 end-to-end broker validation\n"
        "\n"
        "Usage:  live_validation [config_path] [duration_seconds]\n"
        "\n"
        "Config file (/tmp/binance_testnet_config.json by default):\n"
        "  { \"apiKey\": \"...\", \"apiSecret\": \"...\", \"useTestnet\": true }\n"
        "\n"
        "To run against testnet:\n"
        "  1. Create a Binance testnet account at https://testnet.binance.vision/\n"
        "  2. Generate API key + secret there\n"
        "  3. Write the JSON config to /tmp/binance_testnet_config.json\n"
        "  4. Run:  ./build/live_validation\n"
        "\n"
        "The binary uses REAL Binance market data (mainnet stream) and sends\n"
        "orders to the TESTNET REST API by default.  No real money is used.\n"
        "Set useTestnet=false and ARBITRAGE_ALLOW_MAINNET=1 for live trading.\n");
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------
int main(int argc, char* argv[]) noexcept
{
    // -----------------------------------------------------------------------
    // Parse arguments.
    // -----------------------------------------------------------------------
    const char* configPath    = "/tmp/binance_testnet_config.json";
    int         durationSecs  = 60;      // 0 = run until stopped

    if (argc >= 2)
        configPath = argv[1];
    if (argc >= 3)
    {
        durationSecs = std::atoi(argv[2]);
        if (durationSecs < 0)
            durationSecs = 60;
    }
    const bool runIndefinitely = (durationSecs == 0);

    // -----------------------------------------------------------------------
    // Load credentials.
    // -----------------------------------------------------------------------
    const arbitrage::broker::BinanceAuthenticator auth{ configPath };

    if (!auth.isLoaded())
    {
        std::printf("[live_validation] Config not found at: %s\n", configPath);
        printUsage();
        return 0;  // not an error — credentials just not present
    }

    std::printf("[live_validation] Credentials loaded from: %s\n", configPath);
    std::printf("[live_validation] Mode: %s\n",
                auth.isTestnet() ? "TESTNET (safe)" : "MAINNET (real money!)");

    // -----------------------------------------------------------------------
    // Safety: refuse mainnet unless explicitly allowed.
    // -----------------------------------------------------------------------
    if (!auth.isTestnet())
    {
        const char* allowMainnet = std::getenv("ARBITRAGE_ALLOW_MAINNET");
        if (allowMainnet == nullptr || std::strcmp(allowMainnet, "1") != 0)
        {
            std::puts("[live_validation] ERROR: useTestnet=false detected in config.");
            std::puts("  Set ARBITRAGE_ALLOW_MAINNET=1 to permit mainnet trading.");
            std::puts("  Use testnet for all validation until the system is proven.");
            return 1;
        }
        std::puts("[live_validation] WARNING: MAINNET mode — real funds at risk!");
    }

    // -----------------------------------------------------------------------
    // Verify the exchange's trading rules BEFORE anything depends on them.
    //
    // This derives and installs the process-wide precision table; the engine,
    // broker and config conversions below all read it.  If the rules cannot be
    // fetched, understood and represented, nothing starts: the exit code tells the
    // supervisor whether to retry later (76) or wait for a human (78).
    // -----------------------------------------------------------------------
    using arbitrage::exchange::ExchangeRulesGuard;
    using arbitrage::exchange::RulesVenue;
    using arbitrage::exchange::StartupResult;
    using arbitrage::exchange::TripReason;

    const bool        tradingOnTestnet = auth.isTestnet();
    const char* const orderHost        = tradingOnTestnet ? "testnet.binance.vision" : "api.binance.com";

    // Quotes always come from mainnet; when orders go to testnet the rules of BOTH
    // venues must be covered by the precision table and watched for change.
    RulesVenue orderVenue = arbitrage::exchange::makeBinanceRulesVenue(orderHost, orderHost);
    RulesVenue dataVenue;
    if (tradingOnTestnet)
        dataVenue = arbitrage::exchange::makeBinanceRulesVenue("api.binance.com", "api.binance.com");

    ExchangeRulesGuard rulesGuard{ std::move(orderVenue), std::move(dataVenue) };

    const StartupResult rulesStartup = rulesGuard.initialize();
    if (rulesStartup != StartupResult::Ready)
    {
        const bool unsupported = (rulesStartup == StartupResult::Unsupported);
        arbitrage::core::RulesEvent event;
        event.reason      = unsupported ? TripReason::RulesInvalid : TripReason::RulesUnverifiable;
        event.detail      = unsupported ? "exchange rules cannot be represented or traded"
                                        : "exchange rules could not be verified at startup";
        event.exitCode    = unsupported ? arbitrage::exchange::kExitRulesUnsupported
                                        : arbitrage::exchange::kExitRulesUnavailable;
        event.drained     = true;
        event.timestampMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        static_cast<void>(arbitrage::core::writeRulesEvent(arbitrage::core::kRulesEventPath, event));

        std::printf("[live_validation] REFUSING TO START: %s (exit %d)\n",
                    event.detail.c_str(), event.exitCode);
        return event.exitCode;
    }

    // -----------------------------------------------------------------------
    // Load engine config (defaults if file not present).
    // -----------------------------------------------------------------------
    const arbitrage::config::EngineJsonConfig jsonConfig =
        arbitrage::config::EngineJsonConfig::loadFromFile(
            "/tmp/arbitrage_engine_config.json");

    // -----------------------------------------------------------------------
    // Risk limits — use from config, fall back to conservative testnet defaults.
    // -----------------------------------------------------------------------
    arbitrage::broker::KillSwitch::RiskLimits riskLimits = jsonConfig.toRiskLimits();
    if (!jsonConfig.loaded)
    {
        // Conservative defaults for testnet validation, expressed in whole units and
        // converted at the ACTIVE scales: 1 ETH, 0.1 BTC, $100 drawdown.
        const auto& scales = arbitrage::exchange::precision();
        riskLimits.maximumEthInventoryLots    = scales.ethLot;
        riskLimits.maximumBtcInventoryLots    = scales.btcLot / 10;
        riskLimits.maximumDrawdownUsdtTicks   = 100 * scales.usdt;
        riskLimits.maximumTradesPerMinute     = 6u;
    }

    // -----------------------------------------------------------------------
    // Create the live broker.
    // -----------------------------------------------------------------------
    const int  restTimeoutMs  = jsonConfig.loaded ? jsonConfig.restTimeoutMs : 5000;
    arbitrage::broker::LiveBroker broker{ auth, riskLimits, tradingOnTestnet, restTimeoutMs };
    broker.setRulesGuard(&rulesGuard);

    // -----------------------------------------------------------------------
    // Create and configure the engine.
    // -----------------------------------------------------------------------
    arbitrage::core::Engine engine{ jsonConfig.toEngineConfig() };

    // Wire the live broker into the hot thread.
    engine.setBroker(&broker);
    engine.setRulesGuard(&rulesGuard);

    // -----------------------------------------------------------------------
    // Start the telemetry writer (writes /tmp/arbitrage_telemetry.json every second).
    // -----------------------------------------------------------------------
    const std::string telemetryPath =
        jsonConfig.loaded ? jsonConfig.telemetryOutputPath : "/tmp/arbitrage_telemetry.json";
    arbitrage::telemetry::TelemetryWriter telemetry{ engine, &broker, telemetryPath };
    telemetry.setRulesGuard(&rulesGuard);
    telemetry.start();

    // -----------------------------------------------------------------------
    // Start the order I/O thread (pinned to core from config, default 6).
    // -----------------------------------------------------------------------
    const int orderIoCore =
        jsonConfig.loaded ? jsonConfig.orderIoThreadCoreIndex : 6;
    broker.start(orderIoCore);

    // -----------------------------------------------------------------------
    // Install a signal handler so Ctrl+C prints the summary before exiting.
    // -----------------------------------------------------------------------
    std::signal(SIGINT,  handleValidationStop);
    std::signal(SIGTERM, handleValidationStop);

    // -----------------------------------------------------------------------
    // Run the engine in a background thread.
    // Engine::start() blocks internally; we stop it from the timer loop.
    // -----------------------------------------------------------------------
    std::thread engineThread([&engine]() noexcept { engine.start(); });

    // From here on the rules are re-verified continuously; any change closes the gate.
    rulesGuard.startMonitor();

    if (runIndefinitely)
        std::puts("[live_validation] Running until stopped... (Ctrl+C / SIGTERM to stop)");
    else
        std::printf("[live_validation] Running for %d seconds... (Ctrl+C to stop early)\n",
                    durationSecs);

    // -----------------------------------------------------------------------
    // Timer / status loop — print a one-line status every second.
    // -----------------------------------------------------------------------
    const auto startTime = std::chrono::steady_clock::now();
    int lastSecondsElapsed = 0;

    while (!gValidationStop.load(std::memory_order_relaxed))
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));

        // Closes the gate if the rules have gone unverified for too long, even if the
        // monitor thread itself is stuck in a network call.
        rulesGuard.evaluateStaleness();
        if (rulesGuard.isTripped())
            break;

        const auto now     = std::chrono::steady_clock::now();
        const int  elapsed = static_cast<int>(
            std::chrono::duration_cast<std::chrono::seconds>(now - startTime).count());

        if (elapsed != lastSecondsElapsed)
        {
            lastSecondsElapsed = elapsed;

            std::printf("[%3ds] attempts=%llu  completed=%llu  unwound=%llu"
                        "  aborted=%llu  pnl=%+lld ticks  kill=%s\n",
                elapsed,
                static_cast<unsigned long long>(broker.totalTradesAttempted()),
                static_cast<unsigned long long>(broker.totalTradesCompleted()),
                static_cast<unsigned long long>(broker.totalTradesUnwound()),
                static_cast<unsigned long long>(broker.totalTradesAborted()),
                static_cast<long long>(broker.realizedPnlUsdtTicks()),
                broker.killSwitch().isTriggered() ? "TRIGGERED" : "ok");
        }

        if (!runIndefinitely && elapsed >= durationSecs)
            break;
    }

    // -----------------------------------------------------------------------
    // Guarded shutdown.
    //
    // If the rules guard tripped, the gate is already closed: no NEW attempt is
    // accepted.  Let any attempt that has started finish or unwind first — stopping
    // mid-trade would strand a position — then stop everything and exit with the
    // code that makes the supervisor restart us with freshly fetched rules.
    // -----------------------------------------------------------------------
    const bool guardTripped = rulesGuard.isTripped();
    bool       drained      = true;

    if (guardTripped)
    {
        std::printf("[live_validation] RULES GUARD TRIPPED: %s \u2014 %s\n",
                    arbitrage::exchange::tripReasonToString(rulesGuard.tripReason()),
                    rulesGuard.tripDetail().c_str());
        std::puts("[live_validation] No new trades accepted; draining in-flight attempts...");

        drained = arbitrage::core::waitForQuiescence(
            [&broker]() { return broker.isQuiescent(); },
            std::chrono::seconds(30));

        if (!drained)
            std::puts("[live_validation] WARNING: in-flight attempt did not finish within 30s; stopping anyway.");
    }

    rulesGuard.stopMonitor();

    std::puts("[live_validation] Stopping engine...");
    engine.stop();
    engineThread.join();

    telemetry.stop();
    broker.processCompletedAttempts();
    broker.stop();

    if (guardTripped)
    {
        // Belt and braces: the engine sends only MARKET orders, so nothing should be
        // resting, but a changed rule is exactly when assumptions are suspect.
        broker.killSwitch().executeEmergencyCancelAll();
    }

    // -----------------------------------------------------------------------
    // Final summary.
    // -----------------------------------------------------------------------
    std::puts("\n===== LiveValidation Summary =====");
    std::printf("  Duration requested : %d seconds\n", durationSecs);
    std::printf("  Trades attempted   : %llu\n",
        static_cast<unsigned long long>(broker.totalTradesAttempted()));
    std::printf("  Trades completed   : %llu\n",
        static_cast<unsigned long long>(broker.totalTradesCompleted()));
    std::printf("  Trades unwound     : %llu\n",
        static_cast<unsigned long long>(broker.totalTradesUnwound()));
    std::printf("  Trades aborted     : %llu\n",
        static_cast<unsigned long long>(broker.totalTradesAborted()));
    std::printf("  Realized PnL       : %+lld USDT ticks (x%+.2f USD)\n",
        static_cast<long long>(broker.realizedPnlUsdtTicks()),
        static_cast<double>(broker.realizedPnlUsdtTicks()) /
            static_cast<double>(arbitrage::exchange::precision().usdt));
    std::printf("  Kill switch        : %s\n",
        broker.killSwitch().isTriggered() ? "TRIGGERED" : "not triggered");

    if (guardTripped)
    {
        arbitrage::core::RulesEvent event;
        event.reason      = rulesGuard.tripReason();
        event.detail      = rulesGuard.tripDetail();
        event.exitCode    = arbitrage::exchange::exitCodeForTrip(event.reason);
        event.fingerprint = rulesGuard.baselineFingerprint();
        event.drained     = drained;
        event.timestampMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();

        if (!arbitrage::core::writeRulesEvent(arbitrage::core::kRulesEventPath, event))
            std::fprintf(stderr, "[live_validation] could not write %s\n", arbitrage::core::kRulesEventPath);

        std::printf("  Exchange rules     : TRIPPED (%s) -> exit %d, supervisor should restart\n",
                    arbitrage::exchange::tripReasonToString(event.reason), event.exitCode);
        return event.exitCode;
    }

    return 0;
}
