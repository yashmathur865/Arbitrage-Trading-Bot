# Project Map — every file, and the order to read them

A C++20 triangular-arbitrage engine (BTCUSDT → ETHUSDT → ETHBTC on Binance) with a Python control plane.
Every source file is listed once, in **reading order**: each file only depends on files above it.
`build/` (generated), `.git/` and `__pycache__/` are not listed.

How to use it: read top to bottom. Each section says what you should understand before moving on.
A header (`.hpp`) is the contract; the `.cpp` next to it is the implementation. Read the header first.

## Contents

0. [Orientation documents](#0-orientation-documents)
1. [Build system](#1-build-system)
2. [Platform and measurement harness](#2-platform-and-measurement-harness)
3. [Network layer](#3-network-layer)
4. [Exchange types, precision and parsing](#4-exchange-types-precision-and-parsing)
5. [Order book](#5-order-book)
6. [Ingest pipeline and engine](#6-ingest-pipeline-and-engine)
7. [Strategy](#7-strategy)
8. [Replay and honest simulation](#8-replay-and-honest-simulation)
9. [Exchange-rules guard and safe shutdown](#9-exchange-rules-guard-and-safe-shutdown)
10. [Live broker](#10-live-broker)
11. [Configuration and telemetry](#11-configuration-and-telemetry)
12. [Executables (validation binaries)](#12-executables-validation-binaries)
13. [Python control plane](#13-python-control-plane)
14. [Deployment](#14-deployment)
15. [Tests](#15-tests)
16. [Leftovers worth knowing about](#16-leftovers-worth-knowing-about)

## The picture in one minute

```mermaid
flowchart LR
    WS[Binance depth stream] --> IO[IoThread]
    REST[REST snapshot] --> IO
    IO -->|DepthUpdate: Delta / Snapshot / Invalidate| RING[(SpscRing)]
    RING --> HOT[HotThread]
    HOT --> BOOK[ThreeSymbolBook]
    BOOK --> SNAP[CrossRateSnapshot]
    SNAP --> STRAT[StrategyEngine]
    STRAT -->|profitable| BROKER[LiveBroker]
    BROKER --> ORD[OrderIoThread + LegRiskStateMachine]
    ORD --> BIN[Binance orders]
    GUARD[ExchangeRulesGuard] -. closes gate / exit 75 .-> BROKER
    HOT --> TEL[TelemetryWriter]
    TEL --> PY[Python dashboard + watchdog]
```

Threads: **I/O thread** (network, parsing, integrity decisions) → ring → **hot thread** (book + strategy) →
**order I/O thread** (REST/WebSocket orders). A **rules-guard monitor thread** and a **telemetry thread** run on the side.

---

## 0. Orientation documents

Read these first. Nothing here is code.

| File | What it is |
|---|---|
| [0_Remember/Architecture.md](0_Remember/Architecture.md) | Master plan: goals, phases, the design as originally intended. |
| [0_Remember/Runtime_Architecture_Walkthrough.md](0_Remember/Runtime_Architecture_Walkthrough.md) | Plain-English walk through what runs, on which thread, and where data goes. Best single document to read before the source. |
| [0_Remember/Coding_Guidlines.md](0_Remember/Coding_Guidlines.md) | Naming, error handling, no-exceptions rules the code follows. |
| [0_Remember/Low_Latency_Tricks.md](0_Remember/Low_Latency_Tricks.md) | Why the code looks the way it does: cache lines, rdtsc, ring buffers, CMake tricks. |
| [Notes/Phase_0_Notes.md](Notes/Phase_0_Notes.md) | Personal notes from studying Phase 0. |
| [PROJECT_MAP.md](PROJECT_MAP.md) | This file. |

Phase plans (the history of each layer; read the one matching the section you are in):

| Phase | File | Layer |
|---|---|---|
| 0 | [0_Remember/Phase_0_Implementation_Plan.md](0_Remember/Phase_0_Implementation_Plan.md) | Measurement harness (section 2) |
| 1 | [0_Remember/Phase_1_Implementation_Plan.md](0_Remember/Phase_1_Implementation_Plan.md) | Ingest layer (sections 3, 4, 6) |
| 2 | [0_Remember/Phase_2_Implementation_Plan.md](0_Remember/Phase_2_Implementation_Plan.md) | Book engine (section 5) |
| 3 | [0_Remember/Phase_3_Implementation_Plan.md](0_Remember/Phase_3_Implementation_Plan.md) | Strategy (section 7) |
| 4 | [0_Remember/Phase_4_Implementation_Plan.md](0_Remember/Phase_4_Implementation_Plan.md) | Honest simulator (section 8) |
| 5 | [0_Remember/Phase_5_Implementation_Plan.md](0_Remember/Phase_5_Implementation_Plan.md) | Live broker (section 10) |
| 6 | [0_Remember/Phase_6_Implementation_Plan.md](0_Remember/Phase_6_Implementation_Plan.md) | Production hardening (sections 10, 11) |
| 7 | [0_Remember/Phase_7_Implementation_Plan.md](0_Remember/Phase_7_Implementation_Plan.md) | WebSocket order execution (section 10) |
| 8 | [0_Remember/Phase_8_Implementation_Plan.md](0_Remember/Phase_8_Implementation_Plan.md) | Python control plane (section 13) |
| 9 | [0_Remember/Phase_9_Implementation_Plan.md](0_Remember/Phase_9_Implementation_Plan.md) | Runtime precision, rules guard, depth integrity (sections 4, 6, 9). Read the "Implementation outcome" block at the top. |

## 1. Build system

| File | What it is |
|---|---|
| [CMakeLists.txt](CMakeLists.txt) | Defines every target: `engine_tests`, `engine_tests_sanitized`, `live_validation`, and the `*_validation` binaries. The source lists (`ARBITRAGE_ENGINE_SOURCES`, `ARBITRAGE_TEST_SOURCES`) are the authoritative file list. |
| [build.sh](build.sh) | Wrapper for WSL: incremental build, `clean`, `test`, `san` (sanitizers). |
| [.gitignore](.gitignore) | Ignore rules (build output, caches). |

## 2. Platform and measurement harness

The foundation. You need this to understand every thread boundary and every latency number.

| Order | File | What it is |
|---|---|---|
| 2.1 | [engine/platform/inc/ThreadControl.hpp](engine/platform/inc/ThreadControl.hpp) · [engine/platform/src/ThreadControl.cpp](engine/platform/src/ThreadControl.cpp) | CPU pinning, thread names, realtime priority. No-ops off Linux. |
| 2.2 | [engine/harness/inc/SpscRing.hpp](engine/harness/inc/SpscRing.hpp) | Lock-free single-producer/single-consumer ring: the only way threads talk. **Read this one carefully.** |
| 2.3 | [engine/harness/inc/CpuClock.hpp](engine/harness/inc/CpuClock.hpp) · [engine/harness/src/CpuClock.cpp](engine/harness/src/CpuClock.cpp) | rdtsc timestamps and tick→nanosecond conversion. |
| 2.4 | [engine/harness/inc/LatencyHistogram.hpp](engine/harness/inc/LatencyHistogram.hpp) · [engine/harness/src/LatencyHistogram.cpp](engine/harness/src/LatencyHistogram.cpp) | HDR-style percentile tracker (p50/p99/p99.9). |
| 2.5 | [engine/harness/inc/LatencyProbe.hpp](engine/harness/inc/LatencyProbe.hpp) | RAII scope timer feeding a histogram. |
| 2.6 | [engine/harness/inc/LogRecord.hpp](engine/harness/inc/LogRecord.hpp) | Fixed-size binary log record. |
| 2.7 | [engine/harness/inc/AsyncLogger.hpp](engine/harness/inc/AsyncLogger.hpp) · [engine/harness/src/AsyncLogger.cpp](engine/harness/src/AsyncLogger.cpp) | Asynchronous logger, one ring per producer thread. |
| 2.8 | [engine/harness/inc/RawMessageRecord.hpp](engine/harness/inc/RawMessageRecord.hpp) | One recorded inbound WebSocket frame. |
| 2.9 | [engine/harness/inc/MarketDataRecorder.hpp](engine/harness/inc/MarketDataRecorder.hpp) · [engine/harness/src/MarketDataRecorder.cpp](engine/harness/src/MarketDataRecorder.cpp) | Records raw frames to disk; reader for deterministic replay. |
| 2.10 | [engine/harness/Harness.hpp](engine/harness/Harness.hpp) · [engine/harness/src/Harness.cpp](engine/harness/src/Harness.cpp) | Single-include facade and global logger/recorder lifecycle. |

You should now understand: how a value moves between threads, how time is measured, how logging avoids blocking.

## 3. Network layer

| Order | File | What it is |
|---|---|---|
| 3.1 | [engine/network/inc/TlsConnection.hpp](engine/network/inc/TlsConnection.hpp) · [engine/network/src/TlsConnection.cpp](engine/network/src/TlsConnection.cpp) | Blocking TLS/TCP client. The only place that touches OpenSSL. |
| 3.2 | [engine/network/inc/WebSocketClient.hpp](engine/network/inc/WebSocketClient.hpp) · [engine/network/src/WebSocketClient.cpp](engine/network/src/WebSocketClient.cpp) | RFC 6455 WebSocket client on top of TLS. |
| 3.3 | [engine/network/inc/HttpRestClient.hpp](engine/network/inc/HttpRestClient.hpp) · [engine/network/src/HttpRestClient.cpp](engine/network/src/HttpRestClient.cpp) | Synchronous HTTPS GET for cold-path calls (snapshots, exchangeInfo), with a socket timeout. |

## 4. Exchange types, precision and parsing

Prices and quantities are **integers** (a count of a power-of-ten unit). This section is where that is defined.

| Order | File | What it is |
|---|---|---|
| 4.1 | [engine/exchange/inc/DecimalString.hpp](engine/exchange/inc/DecimalString.hpp) | Exact, overflow-checked decimal string ↔ scaled integer. No floating point. Reports inexact values instead of rounding. |
| 4.2 | [engine/exchange/inc/PrecisionTable.hpp](engine/exchange/inc/PrecisionTable.hpp) · [engine/exchange/src/PrecisionTable.cpp](engine/exchange/src/PrecisionTable.cpp) | The four fixed-point scales, installed once per process from live exchange rules. |
| 4.3 | [engine/exchange/inc/BinanceTypes.hpp](engine/exchange/inc/BinanceTypes.hpp) | `SymbolId`, `PriceLevel`, `DepthUpdate` (kinds: Delta / Snapshot / Invalidate), level capacity. |
| 4.4 | [engine/exchange/inc/BinanceDepthParser.hpp](engine/exchange/inc/BinanceDepthParser.hpp) · [engine/exchange/src/BinanceDepthParser.cpp](engine/exchange/src/BinanceDepthParser.cpp) | simdjson parser for stream frames and REST snapshots. The only file that touches JSON for market data. |
| 4.5 | [engine/exchange/inc/BinanceBookSynchronizer.hpp](engine/exchange/inc/BinanceBookSynchronizer.hpp) · [engine/exchange/src/BinanceBookSynchronizer.cpp](engine/exchange/src/BinanceBookSynchronizer.cpp) | Per-symbol state machine for Binance's snapshot + diff sequencing protocol. |

## 5. Order book

| Order | File | What it is |
|---|---|---|
| 5.1 | [engine/book/inc/OrderBook.hpp](engine/book/inc/OrderBook.hpp) · [engine/book/src/OrderBook.cpp](engine/book/src/OrderBook.cpp) | One symbol's top-20 flat-array book; applies Delta / Snapshot / Invalidate. |
| 5.2 | [engine/book/inc/ThreeSymbolBook.hpp](engine/book/inc/ThreeSymbolBook.hpp) · [engine/book/src/ThreeSymbolBook.cpp](engine/book/src/ThreeSymbolBook.cpp) | The three books, routed by symbol. |
| 5.3 | [engine/book/inc/CrossRateSnapshot.hpp](engine/book/inc/CrossRateSnapshot.hpp) · [engine/book/src/CrossRateSnapshot.cpp](engine/book/src/CrossRateSnapshot.cpp) | Top-of-book across all three symbols; `allSymbolsSynchronized` is the gate the strategy honours. |
| 5.4 | [engine/book/inc/BookChecksum.hpp](engine/book/inc/BookChecksum.hpp) · [engine/book/src/BookChecksum.cpp](engine/book/src/BookChecksum.cpp) | Deterministic book summary for replay verification. |

## 6. Ingest pipeline and engine

How bytes become book updates, and how the threads are wired.

| Order | File | What it is |
|---|---|---|
| 6.1 | [engine/core/inc/DepthIngest.hpp](engine/core/inc/DepthIngest.hpp) · [engine/core/src/DepthIngest.cpp](engine/core/src/DepthIngest.cpp) | Per-frame decision: forward, ignore, re-seed, reconnect, precision loss. Socket-free so it is unit-testable. |
| 6.2 | [engine/core/inc/IoThread.hpp](engine/core/inc/IoThread.hpp) · [engine/core/src/IoThread.cpp](engine/core/src/IoThread.cpp) | Owns the WebSocket; seeds books from snapshots; invalidates on reconnect, gap or ring-full. |
| 6.3 | [engine/core/inc/HotThread.hpp](engine/core/inc/HotThread.hpp) · [engine/core/src/HotThread.cpp](engine/core/src/HotThread.cpp) | Pops updates, applies them to the book, runs the strategy, hands signals to the broker. |
| 6.4 | [engine/core/inc/Engine.hpp](engine/core/inc/Engine.hpp) · [engine/core/src/Engine.cpp](engine/core/src/Engine.cpp) | Composition root: creates the ring and both threads, installs signal handlers. |

## 7. Strategy

Pure functions of a snapshot. Same input, same output.

| Order | File | What it is |
|---|---|---|
| 7.1 | [engine/strategy/inc/FeeConstants.hpp](engine/strategy/inc/FeeConstants.hpp) | Fee model (10 bp per leg, 30 bp break-even). |
| 7.2 | [engine/strategy/inc/TriangularOpportunity.hpp](engine/strategy/inc/TriangularOpportunity.hpp) | Result of one evaluation. |
| 7.3 | [engine/strategy/inc/CrossRateCalculator.hpp](engine/strategy/inc/CrossRateCalculator.hpp) · [engine/strategy/src/CrossRateCalculator.cpp](engine/strategy/src/CrossRateCalculator.cpp) | Fixed-point triangle profit for both directions. |
| 7.4 | [engine/strategy/inc/DepthAwareSizer.hpp](engine/strategy/inc/DepthAwareSizer.hpp) · [engine/strategy/src/DepthAwareSizer.cpp](engine/strategy/src/DepthAwareSizer.cpp) | Maximum tradeable notional from top-of-book depth. |
| 7.5 | [engine/strategy/inc/StrategyEngine.hpp](engine/strategy/inc/StrategyEngine.hpp) · [engine/strategy/src/StrategyEngine.cpp](engine/strategy/src/StrategyEngine.cpp) | Combines the above into one `evaluate()` call. |

## 8. Replay and honest simulation

Offline, deterministic. Optional on a first read, but it shows how the pieces compose without a network.

| Order | File | What it is |
|---|---|---|
| 8.1 | [engine/replay/inc/ReplayEngine.hpp](engine/replay/inc/ReplayEngine.hpp) · [engine/replay/src/ReplayEngine.cpp](engine/replay/src/ReplayEngine.cpp) | Replays a recording into the book. |
| 8.2 | [engine/simulation/inc/SimulatedFill.hpp](engine/simulation/inc/SimulatedFill.hpp) | Result types of a simulated 3-leg fill. |
| 8.3 | [engine/simulation/inc/LatencyModel.hpp](engine/simulation/inc/LatencyModel.hpp) | How many frames pass between signal and fill. |
| 8.4 | [engine/simulation/inc/FillSimulator.hpp](engine/simulation/inc/FillSimulator.hpp) · [engine/simulation/src/FillSimulator.cpp](engine/simulation/src/FillSimulator.cpp) | Fills at fill-time prices, not signal-time prices. |
| 8.5 | [engine/simulation/inc/PnLTracker.hpp](engine/simulation/inc/PnLTracker.hpp) · [engine/simulation/src/PnLTracker.cpp](engine/simulation/src/PnLTracker.cpp) | Win/loss counts, cumulative PnL, drawdown. |
| 8.6 | [engine/simulation/inc/SimulationEngine.hpp](engine/simulation/inc/SimulationEngine.hpp) · [engine/simulation/src/SimulationEngine.cpp](engine/simulation/src/SimulationEngine.cpp) | Book → strategy → fill pipeline over a recording. |

## 9. Exchange-rules guard and safe shutdown

The Phase 9 safety layer: verify the exchange's rules at startup, watch them, stop safely if they change.

| Order | File | What it is |
|---|---|---|
| 9.1 | [engine/exchange/inc/ExchangeRules.hpp](engine/exchange/inc/ExchangeRules.hpp) · [engine/exchange/src/ExchangeRules.cpp](engine/exchange/src/ExchangeRules.cpp) | Parses `exchangeInfo` exactly, fingerprints it, derives the precision table and order limits. |
| 9.2 | [engine/exchange/inc/BinanceRulesVenue.hpp](engine/exchange/inc/BinanceRulesVenue.hpp) · [engine/exchange/src/BinanceRulesVenue.cpp](engine/exchange/src/BinanceRulesVenue.cpp) | Fetches `exchangeInfo` over HTTPS with a bounded timeout. |
| 9.3 | [engine/exchange/inc/ExchangeRulesGuard.hpp](engine/exchange/inc/ExchangeRulesGuard.hpp) · [engine/exchange/src/ExchangeRulesGuard.cpp](engine/exchange/src/ExchangeRulesGuard.cpp) | Startup verification, monitor thread, trip conditions, the trading gate. |
| 9.4 | [engine/core/inc/GuardedShutdown.hpp](engine/core/inc/GuardedShutdown.hpp) · [engine/core/src/GuardedShutdown.cpp](engine/core/src/GuardedShutdown.cpp) | Drain in-flight work, write the event file, choose exit code 75 / 76 / 78. |

Superseded: the old `ExchangeInfoLoader` (see [section 16](#16-leftovers-worth-knowing-about)).

## 10. Live broker

Order execution. Read the types and safety components before the state machine and the I/O thread.

| Order | File | What it is |
|---|---|---|
| 10.1 | [engine/broker/inc/OrderTypes.hpp](engine/broker/inc/OrderTypes.hpp) | Order request/result POD types. |
| 10.2 | [engine/broker/inc/OrderWireFormat.hpp](engine/broker/inc/OrderWireFormat.hpp) | Exact scaled-integer ↔ Binance decimal strings for orders and fills. |
| 10.3 | [engine/broker/inc/OrderQuantityValidator.hpp](engine/broker/inc/OrderQuantityValidator.hpp) | Fail-closed check of every order against the live step / min / max / notional. |
| 10.4 | [engine/broker/inc/BinanceAuthenticator.hpp](engine/broker/inc/BinanceAuthenticator.hpp) · [engine/broker/src/BinanceAuthenticator.cpp](engine/broker/src/BinanceAuthenticator.cpp) | HMAC-SHA256 request signing, key loading. |
| 10.5 | [engine/broker/inc/RateLimiter.hpp](engine/broker/inc/RateLimiter.hpp) · [engine/broker/src/RateLimiter.cpp](engine/broker/src/RateLimiter.cpp) | Enforces Binance order-rate limits. |
| 10.6 | [engine/broker/inc/KillSwitch.hpp](engine/broker/inc/KillSwitch.hpp) · [engine/broker/src/KillSwitch.cpp](engine/broker/src/KillSwitch.cpp) | Risk limits, heartbeat, emergency cancel-all. |
| 10.7 | [engine/broker/inc/BinanceOrderRestClient.hpp](engine/broker/inc/BinanceOrderRestClient.hpp) · [engine/broker/src/BinanceOrderRestClient.cpp](engine/broker/src/BinanceOrderRestClient.cpp) | Signed REST order submit / cancel. |
| 10.8 | [engine/broker/inc/LegRiskStateMachine.hpp](engine/broker/inc/LegRiskStateMachine.hpp) · [engine/broker/src/LegRiskStateMachine.cpp](engine/broker/src/LegRiskStateMachine.cpp) | One three-leg attempt, including the unwind paths. |
| 10.9 | [engine/broker/inc/OrderIoThread.hpp](engine/broker/inc/OrderIoThread.hpp) · [engine/broker/src/OrderIoThread.cpp](engine/broker/src/OrderIoThread.cpp) | Thread that drives the state machine through each REST call; checks the rules gate before a new attempt. |
| 10.10 | [engine/broker/inc/BalanceChecker.hpp](engine/broker/inc/BalanceChecker.hpp) · [engine/broker/src/BalanceChecker.cpp](engine/broker/src/BalanceChecker.cpp) | Account balances before trading. |
| 10.11 | [engine/broker/inc/StartupSafety.hpp](engine/broker/inc/StartupSafety.hpp) · [engine/broker/src/StartupSafety.cpp](engine/broker/src/StartupSafety.cpp) | Cancels orphaned orders left by a crash. |
| 10.12 | [engine/broker/inc/ExecutionMetrics.hpp](engine/broker/inc/ExecutionMetrics.hpp) · [engine/broker/src/ExecutionMetrics.cpp](engine/broker/src/ExecutionMetrics.cpp) | Signal-to-fill latency and slippage. |
| 10.13 | [engine/broker/inc/ListenKeyManager.hpp](engine/broker/inc/ListenKeyManager.hpp) · [engine/broker/src/ListenKeyManager.cpp](engine/broker/src/ListenKeyManager.cpp) | User-data-stream listen key and keep-alive. |
| 10.14 | [engine/broker/inc/UserDataStreamClient.hpp](engine/broker/inc/UserDataStreamClient.hpp) · [engine/broker/src/UserDataStreamClient.cpp](engine/broker/src/UserDataStreamClient.cpp) | Push notifications of order fills. |
| 10.15 | [engine/broker/inc/WebSocketOrderClient.hpp](engine/broker/inc/WebSocketOrderClient.hpp) · [engine/broker/src/WebSocketOrderClient.cpp](engine/broker/src/WebSocketOrderClient.cpp) | Persistent WebSocket order submission (lower latency than REST). |
| 10.16 | [engine/broker/inc/LiveBroker.hpp](engine/broker/inc/LiveBroker.hpp) · [engine/broker/src/LiveBroker.cpp](engine/broker/src/LiveBroker.cpp) | Composition root of everything above; refuses to run without a verified rules guard. |

## 11. Configuration and telemetry

| Order | File | What it is |
|---|---|---|
| 11.1 | [engine/config/inc/EngineJsonConfig.hpp](engine/config/inc/EngineJsonConfig.hpp) · [engine/config/src/EngineJsonConfig.cpp](engine/config/src/EngineJsonConfig.cpp) | Loads engine parameters from the JSON file Python writes. |
| 11.2 | [engine/telemetry/inc/TelemetryWriter.hpp](engine/telemetry/inc/TelemetryWriter.hpp) · [engine/telemetry/src/TelemetryWriter.cpp](engine/telemetry/src/TelemetryWriter.cpp) | Writes the JSON metrics file the dashboard reads every second (including the `rules` section). |

## 12. Executables (validation binaries)

Each has a `main()`. They are how the layers are exercised end to end; read the one for the layer you just studied.

| Binary | File | What it does |
|---|---|---|
| `harness_validation` | [engine/validation/src/HarnessValidation.cpp](engine/validation/src/HarnessValidation.cpp) | Phase 0 smoke test and self-measurement. |
| `ingest_validation` | [engine/validation/src/IngestValidation.cpp](engine/validation/src/IngestValidation.cpp) | Runs the ingest pipeline on live market data. |
| `book_validation` | [engine/validation/src/BookValidation.cpp](engine/validation/src/BookValidation.cpp) | Live book engine plus replay verification. |
| `strategy_validation` | [engine/validation/src/StrategyValidation.cpp](engine/validation/src/StrategyValidation.cpp) | Live strategy engine run. |
| `simulation_validation` | [engine/validation/src/SimulationValidation.cpp](engine/validation/src/SimulationValidation.cpp) | Honest simulator over a recording. |
| `rules_guard_validation` | [engine/validation/src/RulesGuardValidation.cpp](engine/validation/src/RulesGuardValidation.cpp) | Proves "rules changed → stop safely" against the real exchange (no credentials). |
| `live_validation` | [engine/validation/src/LiveValidation.cpp](engine/validation/src/LiveValidation.cpp) | **The real engine binary**: whole pipeline plus broker plus guarded shutdown. This is what the watchdog launches. |
| `broker_integration_tests` | [engine/validation/src/BrokerIntegrationTests.cpp](engine/validation/src/BrokerIntegrationTests.cpp) | Live REST tests against testnet. |
| `websocket_integration_tests` | [engine/validation/src/WebSocketIntegrationTests.cpp](engine/validation/src/WebSocketIntegrationTests.cpp) | Live WebSocket-API tests against testnet. |

## 13. Python control plane

Run beside the engine: configure, supervise, display. Read in this order.

| Order | File | What it is |
|---|---|---|
| 13.1 | [python/requirements.txt](python/requirements.txt) | Python dependencies. |
| 13.2 | [python/config/key_manager.py](python/config/key_manager.py) | AES-256-GCM encrypted credential storage. |
| 13.3 | [python/config/config_builder.py](python/config/config_builder.py) | Interactive CLI that writes the engine config and credentials files. |
| 13.4 | [python/watchdog/binance_rest_cancel.py](python/watchdog/binance_rest_cancel.py) | Standalone emergency cancel-all (does not depend on the engine). |
| 13.5 | [python/watchdog/engine_watchdog.py](python/watchdog/engine_watchdog.py) | Launches and supervises the engine, dead-man's switch, restarts on exit codes 75/76, stops on 78. |
| 13.6 | [python/alerts/alert_manager.py](python/alerts/alert_manager.py) | Telegram / email / console alerts. |
| 13.7 | [python/dashboard/components/telemetry_reader.py](python/dashboard/components/telemetry_reader.py) | Safe reader for the telemetry JSON. |
| 13.8 | [python/dashboard/components/charts.py](python/dashboard/components/charts.py) | Plotly chart builders. |
| 13.9 | [python/dashboard/streamlit_app.py](python/dashboard/streamlit_app.py) | Streamlit home / overview page. |
| 13.10 | [python/dashboard/pages/1_Overview.py](python/dashboard/pages/1_Overview.py) · [python/dashboard/pages/2_Market_Data.py](python/dashboard/pages/2_Market_Data.py) · [python/dashboard/pages/3_Execution.py](python/dashboard/pages/3_Execution.py) · [python/dashboard/pages/4_Post_Trade.py](python/dashboard/pages/4_Post_Trade.py) | Dashboard pages: overview redirect, market data, execution latency, trade history. |
| 13.11 | [python/dashboard/flask_app.py](python/dashboard/flask_app.py) | Simpler Flask alternative dashboard. |
| 13.12 | [python/analysis/trade_log_parser.py](python/analysis/trade_log_parser.py) | Archived telemetry → trade-by-trade log. |
| 13.13 | [python/analysis/replay_compare.py](python/analysis/replay_compare.py) | Compares live results with simulation predictions. |
| 13.14 | [python/telemetry_generator.py](python/telemetry_generator.py) | Writes mock telemetry for dashboard testing. |

Package markers (empty `__init__.py`):
[python/__init__.py](python/__init__.py) ·
[python/alerts/__init__.py](python/alerts/__init__.py) ·
[python/analysis/__init__.py](python/analysis/__init__.py) ·
[python/config/__init__.py](python/config/__init__.py) ·
[python/dashboard/__init__.py](python/dashboard/__init__.py) ·
[python/dashboard/components/__init__.py](python/dashboard/components/__init__.py) ·
[python/dashboard/pages/__init__.py](python/dashboard/pages/__init__.py) ·
[python/tests/__init__.py](python/tests/__init__.py) ·
[python/watchdog/__init__.py](python/watchdog/__init__.py)

## 14. Deployment

| File | What it is |
|---|---|
| [deploy/setup.sh](deploy/setup.sh) | One-time setup of the Python stack and engine build on a server. |
| [deploy/engine.service](deploy/engine.service) | systemd unit that runs the **watchdog** (which runs the engine). |
| [deploy/dashboard.service](deploy/dashboard.service) | systemd unit for the Streamlit dashboard. |

## 15. Tests

All GoogleTest files are compiled into `engine_tests` (and `engine_tests_sanitized`). Read the test next to the
section it covers: tests are the best examples of how each class is meant to be used.

### Harness and platform (section 2)

| File | Covers |
|---|---|
| [engine/validation/src/BuildSystemTests.cpp](engine/validation/src/BuildSystemTests.cpp) | Compile-time configuration. |
| [engine/validation/src/ThreadControlTests.cpp](engine/validation/src/ThreadControlTests.cpp) | CPU pinning, priority, naming. |
| [engine/validation/src/SpscRingTests.cpp](engine/validation/src/SpscRingTests.cpp) | Ring correctness and ordering. |
| [engine/validation/src/CpuClockTests.cpp](engine/validation/src/CpuClockTests.cpp) | Timestamp calibration and monotonicity. |
| [engine/validation/src/LatencyHistogramTests.cpp](engine/validation/src/LatencyHistogramTests.cpp) | Bucket mapping and percentile accuracy. |
| [engine/validation/src/LatencyProbeTests.cpp](engine/validation/src/LatencyProbeTests.cpp) | RAII scope timer. |
| [engine/validation/src/LogRecordTests.cpp](engine/validation/src/LogRecordTests.cpp) | Binary log record. |
| [engine/validation/src/AsyncLoggerTests.cpp](engine/validation/src/AsyncLoggerTests.cpp) | Async logger rings and file output. |
| [engine/validation/src/MarketDataRecorderTests.cpp](engine/validation/src/MarketDataRecorderTests.cpp) | Recorder and replay reader. |
| [engine/validation/src/HarnessTests.cpp](engine/validation/src/HarnessTests.cpp) | The facade as a whole. |

### Network, exchange and ingest (sections 3, 4, 6)

| File | Covers |
|---|---|
| [engine/validation/src/TlsConnectionTests.cpp](engine/validation/src/TlsConnectionTests.cpp) | TLS lifecycle (live tests skip without network). |
| [engine/validation/src/WebSocketClientTests.cpp](engine/validation/src/WebSocketClientTests.cpp) | Frame encoding, handshake. |
| [engine/validation/src/HttpRestClientTests.cpp](engine/validation/src/HttpRestClientTests.cpp) | Chunked decoding, error handling. |
| [engine/validation/src/PrecisionTests.cpp](engine/validation/src/PrecisionTests.cpp) | Exact decimal parsing and the precision table. |
| [engine/validation/src/BinanceDepthParserTests.cpp](engine/validation/src/BinanceDepthParserTests.cpp) | `DepthUpdate` layout and frame parsing. |
| [engine/validation/src/BinanceBookSynchronizerTests.cpp](engine/validation/src/BinanceBookSynchronizerTests.cpp) | Snapshot + diff sync state machine. |
| [engine/validation/src/DepthIntegrityTests.cpp](engine/validation/src/DepthIntegrityTests.cpp) | Capacity, snapshot seeding, invalidation, `DepthIngest` decisions. |
| [engine/validation/src/IoThreadTests.cpp](engine/validation/src/IoThreadTests.cpp) | I/O thread lifecycle. |
| [engine/validation/src/IngestUnitTests.cpp](engine/validation/src/IngestUnitTests.cpp) | The whole ingest pipeline offline. |

### Book, strategy, simulation (sections 5, 7, 8)

| File | Covers |
|---|---|
| [engine/validation/src/BookUnitTests.cpp](engine/validation/src/BookUnitTests.cpp) | Order books, snapshot, checksum, replay determinism. |
| [engine/validation/src/StrategyUnitTests.cpp](engine/validation/src/StrategyUnitTests.cpp) | Cross-rate, sizer, strategy engine. |
| [engine/validation/src/SimulationUnitTests.cpp](engine/validation/src/SimulationUnitTests.cpp) | Fill simulator, PnL, simulation engine. |

### Exchange rules and broker (sections 9, 10)

| File | Covers |
|---|---|
| [engine/validation/inc/RulesTestSupport.hpp](engine/validation/inc/RulesTestSupport.hpp) | Shared helpers: fixtures, synthetic exchangeInfo, fake venues. |
| [engine/validation/src/ExchangeRulesTests.cpp](engine/validation/src/ExchangeRulesTests.cpp) | Rules parsing, fingerprint, derivation, order validation. |
| [engine/validation/src/ExchangeRulesGuardTests.cpp](engine/validation/src/ExchangeRulesGuardTests.cpp) | Guard startup, change detection, staleness, guarded shutdown. |
| [engine/validation/src/BrokerUnitTests.cpp](engine/validation/src/BrokerUnitTests.cpp) | Phase 5 broker components. |
| [engine/validation/src/Phase6UnitTests.cpp](engine/validation/src/Phase6UnitTests.cpp) | Phase 6 hardening components (offline). |
| [engine/validation/src/Phase7UnitTests.cpp](engine/validation/src/Phase7UnitTests.cpp) | Phase 7 WebSocket-order components (offline). |

### Test data (real exchange captures)

| File | What it is |
|---|---|
| [engine/validation/fixtures/exchangeinfo_mainnet.json](engine/validation/fixtures/exchangeinfo_mainnet.json) | Real mainnet `exchangeInfo` response. |
| [engine/validation/fixtures/exchangeinfo_testnet.json](engine/validation/fixtures/exchangeinfo_testnet.json) | Real testnet response. |
| [engine/validation/fixtures/exchangeinfo_mainnet_later.json](engine/validation/fixtures/exchangeinfo_mainnet_later.json) | Mainnet capture ~15 hours later (only `maxQty` drifted). |

### Python tests

| File | Covers |
|---|---|
| [python/tests/test_watchdog_rules.py](python/tests/test_watchdog_rules.py) | Watchdog handling of exit codes 75 / 76 / 78. Run: `python3 -m unittest python.tests.test_watchdog_rules`. |

## 16. Leftovers worth knowing about

| File | Status |
|---|---|
| [engine/exchange/src/ExchangeInfoLoader.cpp](engine/exchange/src/ExchangeInfoLoader.cpp) | **Dead code.** The old fail-open loader, replaced by `ExchangeRules` + `ExchangeRulesGuard`. Its header was deleted and it is not in `CMakeLists.txt`, so it cannot compile. Safe to delete. |
| [a.out](a.out) | Stray compiler output at the repo root. Safe to delete. |

---

## Suggested first-pass route (if you only have an afternoon)

1. [0_Remember/Runtime_Architecture_Walkthrough.md](0_Remember/Runtime_Architecture_Walkthrough.md)
2. [engine/harness/inc/SpscRing.hpp](engine/harness/inc/SpscRing.hpp)
3. [engine/exchange/inc/PrecisionTable.hpp](engine/exchange/inc/PrecisionTable.hpp) and [engine/exchange/inc/BinanceTypes.hpp](engine/exchange/inc/BinanceTypes.hpp)
4. [engine/core/src/IoThread.cpp](engine/core/src/IoThread.cpp) (the producer)
5. [engine/core/src/HotThread.cpp](engine/core/src/HotThread.cpp) (the consumer)
6. [engine/book/src/OrderBook.cpp](engine/book/src/OrderBook.cpp)
7. [engine/strategy/src/StrategyEngine.cpp](engine/strategy/src/StrategyEngine.cpp)
8. [engine/broker/src/LegRiskStateMachine.cpp](engine/broker/src/LegRiskStateMachine.cpp)
9. [engine/exchange/inc/ExchangeRulesGuard.hpp](engine/exchange/inc/ExchangeRulesGuard.hpp)
10. [engine/validation/src/LiveValidation.cpp](engine/validation/src/LiveValidation.cpp) (how it all starts and stops)
