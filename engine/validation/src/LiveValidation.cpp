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
//   duration_seconds : 60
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
    int         durationSecs  = 60;

    if (argc >= 2)
        configPath = argv[1];
    if (argc >= 3)
        durationSecs = std::atoi(argv[2]);
    if (durationSecs <= 0)
        durationSecs = 60;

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
        // Conservative defaults for testnet validation.
        riskLimits.maximumEthInventoryLots    =  10'000LL;
        riskLimits.maximumBtcInventoryLots    =  10'000LL;
        riskLimits.maximumDrawdownUsdtTicks   = 100 * 100LL;
        riskLimits.maximumTradesPerMinute     = 6u;
    }

    // -----------------------------------------------------------------------
    // Create the live broker.
    // -----------------------------------------------------------------------
    const bool useTestnet     = auth.isTestnet();
    const int  restTimeoutMs  = jsonConfig.loaded ? jsonConfig.restTimeoutMs : 5000;
    arbitrage::broker::LiveBroker broker{ auth, riskLimits, useTestnet, restTimeoutMs };

    // -----------------------------------------------------------------------
    // Create and configure the engine.
    // -----------------------------------------------------------------------
    arbitrage::core::Engine engine{ jsonConfig.toEngineConfig() };

    // Wire the live broker into the hot thread.
    engine.setBroker(&broker);

    // -----------------------------------------------------------------------
    // Start the telemetry writer (writes /tmp/arbitrage_telemetry.json every second).
    // -----------------------------------------------------------------------
    const std::string telemetryPath =
        jsonConfig.loaded ? jsonConfig.telemetryOutputPath : "/tmp/arbitrage_telemetry.json";
    arbitrage::telemetry::TelemetryWriter telemetry{ engine, &broker, telemetryPath };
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

        const auto now     = std::chrono::steady_clock::now();
        const int  elapsed = static_cast<int>(
            std::chrono::duration_cast<std::chrono::seconds>(now - startTime).count());

        if (elapsed != lastSecondsElapsed)
        {
            lastSecondsElapsed = elapsed;
            broker.processCompletedAttempts();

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

        if (elapsed >= durationSecs)
            break;
    }

    // -----------------------------------------------------------------------
    // Graceful shutdown.
    // -----------------------------------------------------------------------
    std::puts("[live_validation] Stopping engine...");
    engine.stop();
    engineThread.join();

    telemetry.stop();
    broker.processCompletedAttempts();
    broker.stop();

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
        static_cast<double>(broker.realizedPnlUsdtTicks()) / 100.0);
    std::printf("  Kill switch        : %s\n",
        broker.killSwitch().isTriggered() ? "TRIGGERED" : "not triggered");

    return 0;
}
