cmake_minimum_required(VERSION 3.22)
project(arbitrage_engine VERSION 0.1.0 LANGUAGES CXX)

# ---------------------------------------------------------------------------
# Language standard
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ---------------------------------------------------------------------------
# Platform detection
# ---------------------------------------------------------------------------
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(ARBITRAGE_PLATFORM_LINUX TRUE)
    message(STATUS "Platform: Linux (WSL2 or native) — full hot-path features enabled")
else()
    set(ARBITRAGE_PLATFORM_LINUX FALSE)
    message(STATUS "Platform: ${CMAKE_SYSTEM_NAME} — stub mode, hot-path features disabled")
endif()

# ---------------------------------------------------------------------------
# Base options — shared by engine AND tests
# Warnings, include paths, platform definitions. No -fno-exceptions here
# so GTest (which needs exceptions) can link against the same definitions.
# ---------------------------------------------------------------------------
add_library(arbitrage_base_options INTERFACE)

target_compile_options(arbitrage_base_options INTERFACE
    -Wall
    -Wextra
    -Wpedantic
    -Wconversion
    -Wshadow
    -Wno-unused-parameter
)
target_include_directories(arbitrage_base_options INTERFACE
    ${CMAKE_SOURCE_DIR}/engine
)
if(ARBITRAGE_PLATFORM_LINUX)
    target_compile_definitions(arbitrage_base_options INTERFACE ARBITRAGE_PLATFORM_LINUX)
endif()

# ---------------------------------------------------------------------------
# Engine hot-path options — production code only, never applied to tests
# Disables exceptions and RTTI; the hot path never throws and never queries types.
# ---------------------------------------------------------------------------
add_library(arbitrage_engine_options INTERFACE)
target_link_libraries(arbitrage_engine_options INTERFACE arbitrage_base_options)
target_compile_options(arbitrage_engine_options INTERFACE
    -fno-exceptions
    $<$<CONFIG:Release>:-O3 -march=native -fno-rtti -DNDEBUG>
    $<$<CONFIG:Debug>:-g -O0>
)

# ---------------------------------------------------------------------------
# Sanitizer options — ASan + UBSan, Debug-level optimisation
# ---------------------------------------------------------------------------
add_library(arbitrage_sanitizer_options INTERFACE)
target_link_libraries(arbitrage_sanitizer_options INTERFACE arbitrage_base_options)
target_compile_options(arbitrage_sanitizer_options INTERFACE
    -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
)
target_link_options(arbitrage_sanitizer_options INTERFACE
    -fsanitize=address,undefined
)

# ---------------------------------------------------------------------------
# Threads
# ---------------------------------------------------------------------------
find_package(Threads REQUIRED)

# ---------------------------------------------------------------------------
# OpenSSL — required for TLS (Phase 1 ingest layer).
# Install on Ubuntu: sudo apt install libssl-dev
# ---------------------------------------------------------------------------
find_package(OpenSSL REQUIRED)

# ---------------------------------------------------------------------------
# Google Test — downloaded and built automatically on first configure.
# Requires internet access on first run; cached in the build tree after that.
# ---------------------------------------------------------------------------
include(FetchContent)

FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG        v1.14.0
    GIT_SHALLOW    TRUE     # only fetch the tag, not full history
)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(BUILD_GMOCK             ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST          OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

# ---------------------------------------------------------------------------
# simdjson — SIMD JSON parsing for Binance depth-update frames (Phase 1).
# The only place in the engine that parses raw JSON is BinanceDepthParser.
# ---------------------------------------------------------------------------
FetchContent_Declare(
    simdjson
    GIT_REPOSITORY https://github.com/simdjson/simdjson.git
    GIT_TAG        v3.6.0
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(simdjson)

include(GoogleTest)
enable_testing()

# ---------------------------------------------------------------------------
# Engine implementation sources — every sub-phase adds new .cpp files here.
# Templates (SpscRing) stay header-only; hot-path inlines stay in headers too.
# ---------------------------------------------------------------------------
set(ARBITRAGE_ENGINE_SOURCES
    engine/platform/src/ThreadControl.cpp
    engine/harness/src/CpuClock.cpp
    engine/harness/src/LatencyHistogram.cpp
    engine/harness/src/AsyncLogger.cpp
    engine/harness/src/MarketDataRecorder.cpp
    engine/harness/src/Harness.cpp
    engine/network/src/TlsConnection.cpp
    engine/network/src/WebSocketClient.cpp
    engine/network/src/HttpRestClient.cpp
    engine/exchange/src/PrecisionTable.cpp
    engine/exchange/src/ExchangeRules.cpp
    engine/exchange/src/ExchangeRulesGuard.cpp
    engine/exchange/src/BinanceRulesVenue.cpp
    engine/exchange/src/BinanceDepthParser.cpp
    engine/exchange/src/BinanceBookSynchronizer.cpp
    engine/core/src/IoThread.cpp
    engine/core/src/DepthIngest.cpp
    engine/core/src/GuardedShutdown.cpp
    engine/core/src/HotThread.cpp
    engine/core/src/Engine.cpp
    engine/book/src/OrderBook.cpp
    engine/book/src/ThreeSymbolBook.cpp
    engine/book/src/BookChecksum.cpp
    engine/book/src/CrossRateSnapshot.cpp
    engine/replay/src/ReplayEngine.cpp
    engine/strategy/src/CrossRateCalculator.cpp
    engine/strategy/src/DepthAwareSizer.cpp
    engine/strategy/src/StrategyEngine.cpp
    engine/simulation/src/FillSimulator.cpp
    engine/simulation/src/PnLTracker.cpp
    engine/simulation/src/SimulationEngine.cpp
    engine/broker/src/BinanceAuthenticator.cpp
    engine/broker/src/RateLimiter.cpp
    engine/broker/src/BinanceOrderRestClient.cpp
    engine/broker/src/KillSwitch.cpp
    engine/broker/src/LegRiskStateMachine.cpp
    engine/broker/src/OrderIoThread.cpp
    engine/broker/src/LiveBroker.cpp
    engine/broker/src/StartupSafety.cpp
    engine/config/src/EngineJsonConfig.cpp
    engine/telemetry/src/TelemetryWriter.cpp
    engine/broker/src/ListenKeyManager.cpp
    engine/broker/src/UserDataStreamClient.cpp
    engine/broker/src/WebSocketOrderClient.cpp
    engine/broker/src/BalanceChecker.cpp
    engine/broker/src/ExecutionMetrics.cpp
)

# ---------------------------------------------------------------------------
# Test sources — every sub-phase adds a new *Tests.cpp here
# ---------------------------------------------------------------------------
set(ARBITRAGE_TEST_SOURCES
    engine/validation/src/BuildSystemTests.cpp
    engine/validation/src/ThreadControlTests.cpp
    engine/validation/src/SpscRingTests.cpp
    engine/validation/src/CpuClockTests.cpp
    engine/validation/src/LatencyHistogramTests.cpp
    engine/validation/src/LatencyProbeTests.cpp
    engine/validation/src/LogRecordTests.cpp
    engine/validation/src/AsyncLoggerTests.cpp
    engine/validation/src/HarnessTests.cpp
    engine/validation/src/MarketDataRecorderTests.cpp
    engine/validation/src/TlsConnectionTests.cpp
    engine/validation/src/WebSocketClientTests.cpp
    engine/validation/src/HttpRestClientTests.cpp
    engine/validation/src/BinanceDepthParserTests.cpp
    engine/validation/src/BinanceBookSynchronizerTests.cpp
    engine/validation/src/IoThreadTests.cpp
    engine/validation/src/IngestUnitTests.cpp
    engine/validation/src/BookUnitTests.cpp
    engine/validation/src/StrategyUnitTests.cpp
    engine/validation/src/SimulationUnitTests.cpp
    engine/validation/src/BrokerUnitTests.cpp
    engine/validation/src/Phase6UnitTests.cpp
    engine/validation/src/Phase7UnitTests.cpp
    engine/validation/src/PrecisionTests.cpp
    engine/validation/src/ExchangeRulesTests.cpp
    engine/validation/src/ExchangeRulesGuardTests.cpp
    engine/validation/src/DepthIntegrityTests.cpp
)

# ---------------------------------------------------------------------------
# Target: engine_tests  (Release — measures real performance in tests)
# ---------------------------------------------------------------------------
add_executable(engine_tests ${ARBITRAGE_TEST_SOURCES} ${ARBITRAGE_ENGINE_SOURCES})

target_link_libraries(engine_tests PRIVATE
    arbitrage_base_options
    GTest::gtest_main
    GTest::gmock
    OpenSSL::SSL
    OpenSSL::Crypto
    simdjson
    Threads::Threads
)
target_compile_options(engine_tests PRIVATE
    $<$<CONFIG:Release>:-O3 -march=native -DNDEBUG>
    $<$<CONFIG:Debug>:-g -O0>
)
# Real exchangeInfo captures used by the exchange-rules tests.
target_compile_definitions(engine_tests PRIVATE
    ARBITRAGE_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/engine/validation/fixtures"
)
gtest_discover_tests(engine_tests)

# ---------------------------------------------------------------------------
# Link Time Optimisation (LTO) — release build of selected targets.
# Small hot-path helpers (LatencyProbe and LogRecord::build) are defined in
# headers, so optimized non-LTO builds can inline them during compilation.
# LTO remains an additional whole-program optimization, not a requirement for
# seeing these helper definitions at their call sites.
#
# Deliberately NOT applied to engine_tests_sanitized: ASan/UBSan builds stay
# simple, fast, and free of any LTO/sanitizer interaction edge cases.
# ---------------------------------------------------------------------------
include(CheckIPOSupported)
check_ipo_supported(RESULT isIpoSupported OUTPUT ipoCheckOutput LANGUAGES CXX)
if(isIpoSupported)
    set_property(TARGET engine_tests
                 PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
    message(STATUS "LTO: enabled for engine_tests Release build")
else()
    message(STATUS "LTO: not supported on this toolchain (${ipoCheckOutput})")
endif()

# ---------------------------------------------------------------------------
# Target: engine_tests_sanitized  (ASan + UBSan — catches memory bugs)
# ---------------------------------------------------------------------------
add_executable(engine_tests_sanitized ${ARBITRAGE_TEST_SOURCES} ${ARBITRAGE_ENGINE_SOURCES})

target_link_libraries(engine_tests_sanitized PRIVATE
    arbitrage_sanitizer_options
    GTest::gtest_main
    GTest::gmock
    OpenSSL::SSL
    OpenSSL::Crypto
    simdjson
    Threads::Threads
)
target_compile_definitions(engine_tests_sanitized PRIVATE
    ARBITRAGE_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/engine/validation/fixtures"
)
gtest_discover_tests(engine_tests_sanitized TEST_SUFFIX _sanitized)

# ---------------------------------------------------------------------------
# Target: live_validation — Phase 5.10 end-to-end broker validation binary.
#
# Connects the full engine pipeline against the Binance market-data stream and
# sends orders to the testnet (or mainnet with ARBITRAGE_ALLOW_MAINNET=1).
# Requires a JSON credential file at /tmp/binance_testnet_config.json or the
# path passed as the first argument.  Exits cleanly if no credentials found.
# ---------------------------------------------------------------------------
add_executable(live_validation
    ${ARBITRAGE_ENGINE_SOURCES}
    engine/validation/src/LiveValidation.cpp
)
target_link_libraries(live_validation PRIVATE
    arbitrage_engine_options
    OpenSSL::SSL
    OpenSSL::Crypto
    simdjson
    Threads::Threads
)
target_compile_options(live_validation PRIVATE
    $<$<CONFIG:Release>:-O3 -march=native -DNDEBUG>
    $<$<CONFIG:Debug>:-g -O0>
)
if(isIpoSupported)
    set_property(TARGET live_validation
                 PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
endif()

# ---------------------------------------------------------------------------
# Target: broker_integration_tests — Phase 6.8 live testnet REST tests.
# Requires /tmp/binance_testnet_config.json.  All tests GTEST_SKIP when absent.
# Run separately from engine_tests: ./build/broker_integration_tests
# ---------------------------------------------------------------------------
add_executable(broker_integration_tests
    ${ARBITRAGE_ENGINE_SOURCES}
    engine/validation/src/BrokerIntegrationTests.cpp
)
target_link_libraries(broker_integration_tests PRIVATE
    arbitrage_base_options
    GTest::gtest_main
    OpenSSL::SSL
    OpenSSL::Crypto
    simdjson
    Threads::Threads
)
target_compile_options(broker_integration_tests PRIVATE
    $<$<CONFIG:Debug>:-g -O0>
)

# ---------------------------------------------------------------------------
# Target: websocket_integration_tests — Phase 7.7 WS API + UDS live tests.
# Requires /tmp/binance_testnet_config.json.  All tests GTEST_SKIP when absent.
# Run separately: ./build/websocket_integration_tests
# ---------------------------------------------------------------------------
add_executable(websocket_integration_tests
    ${ARBITRAGE_ENGINE_SOURCES}
    engine/validation/src/WebSocketIntegrationTests.cpp
)
target_link_libraries(websocket_integration_tests PRIVATE
    arbitrage_base_options
    GTest::gtest_main
    OpenSSL::SSL
    OpenSSL::Crypto
    simdjson
    Threads::Threads
)
target_compile_options(websocket_integration_tests PRIVATE
    $<$<CONFIG:Debug>:-g -O0>
)

# ---------------------------------------------------------------------------
# Default build type
# ---------------------------------------------------------------------------
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    message(STATUS "No build type specified — defaulting to Release")
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ---------------------------------------------------------------------------
# Target: harness_validation  (standalone Phase 0 smoke test + self-measurement)
#
# Not a GTest binary — has its own main().  Uses engine-grade compiler flags
# (-fno-exceptions, -O3 -march=native) and LTO so measured latencies reflect
# production conditions.
# ---------------------------------------------------------------------------
add_executable(harness_validation
    engine/validation/src/HarnessValidation.cpp
    ${ARBITRAGE_ENGINE_SOURCES}
)
target_link_libraries(harness_validation PRIVATE
    arbitrage_engine_options
    OpenSSL::SSL
    OpenSSL::Crypto
    simdjson
    Threads::Threads
)
target_compile_options(harness_validation PRIVATE
    $<$<CONFIG:Release>:-O3 -march=native -DNDEBUG>
    $<$<CONFIG:Debug>:-g -O0>
)
if(isIpoSupported)
    set_property(TARGET harness_validation
                 PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
endif()

# ---------------------------------------------------------------------------
# Target: ingest_validation  (standalone Phase 1 live ingest validation)
#
# Runs the full Engine pipeline against real Binance data for 60 seconds and
# verifies every Phase 1 acceptance criterion.  Uses the same production-grade
# compiler flags as harness_validation.
# ---------------------------------------------------------------------------
add_executable(ingest_validation
    engine/validation/src/IngestValidation.cpp
    ${ARBITRAGE_ENGINE_SOURCES}
)
target_link_libraries(ingest_validation PRIVATE
    arbitrage_engine_options
    OpenSSL::SSL
    OpenSSL::Crypto
    simdjson
    Threads::Threads
)
target_compile_options(ingest_validation PRIVATE
    $<$<CONFIG:Release>:-O3 -march=native -DNDEBUG>
    $<$<CONFIG:Debug>:-g -O0>
)
if(isIpoSupported)
    set_property(TARGET ingest_validation
                 PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
endif()

# ---------------------------------------------------------------------------
# Target: book_validation  (standalone Phase 2 live book-engine validation)
#
# Runs Engine + HotThread + ReplayEngine against real Binance data for
# 120 seconds and verifies all Phase 2 acceptance criteria.  Not a ctest
# target — requires a live network connection to run.
# ---------------------------------------------------------------------------
add_executable(book_validation
    engine/validation/src/BookValidation.cpp
    ${ARBITRAGE_ENGINE_SOURCES}
)
target_link_libraries(book_validation PRIVATE
    arbitrage_engine_options
    OpenSSL::SSL
    OpenSSL::Crypto
    simdjson
    Threads::Threads
)
target_compile_options(book_validation PRIVATE
    $<$<CONFIG:Release>:-O3 -march=native -DNDEBUG>
    $<$<CONFIG:Debug>:-g -O0>
)
if(isIpoSupported)
    set_property(TARGET book_validation
                 PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
endif()

# ---------------------------------------------------------------------------
# Target: strategy_validation  (standalone Phase 3 live strategy validation)
#
# Runs Engine + HotThread + StrategyEngine against real Binance data for
# 120 seconds and verifies all Phase 3 acceptance criteria including that
# real arbitrage opportunities are detected.
# ---------------------------------------------------------------------------
add_executable(strategy_validation
    engine/validation/src/StrategyValidation.cpp
    ${ARBITRAGE_ENGINE_SOURCES}
)
target_link_libraries(strategy_validation PRIVATE
    arbitrage_engine_options
    OpenSSL::SSL
    OpenSSL::Crypto
    simdjson
    Threads::Threads
)
target_compile_options(strategy_validation PRIVATE
    $<$<CONFIG:Release>:-O3 -march=native -DNDEBUG>
    $<$<CONFIG:Debug>:-g -O0>
)
if(isIpoSupported)
    set_property(TARGET strategy_validation
                 PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
endif()

# ---------------------------------------------------------------------------
# Target: simulation_validation  (standalone Phase 4 offline simulation)
#
# Replays a recorded .bin file through the honest fill simulator and verifies
# determinism + throughput.  Offline — does not require a network connection.
# ---------------------------------------------------------------------------
add_executable(simulation_validation
    engine/validation/src/SimulationValidation.cpp
    ${ARBITRAGE_ENGINE_SOURCES}
)
target_link_libraries(simulation_validation PRIVATE
    arbitrage_engine_options
    OpenSSL::SSL
    OpenSSL::Crypto
    simdjson
    Threads::Threads
)
target_compile_options(simulation_validation PRIVATE
    $<$<CONFIG:Release>:-O3 -march=native -DNDEBUG>
    $<$<CONFIG:Debug>:-g -O0>
)
if(isIpoSupported)
    set_property(TARGET simulation_validation
                 PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
endif()

# ---------------------------------------------------------------------------
# Target: rules_guard_validation  (standalone Phase 9 exchange-rules guard check)
#
# Fetches the real public exchangeInfo, proves the guard stays quiet on the
# real rules, then proves a changed rule trips it and shuts down safely
# (exit code 75).  No credentials needed; requires network access.
# ---------------------------------------------------------------------------
add_executable(rules_guard_validation
    engine/validation/src/RulesGuardValidation.cpp
    ${ARBITRAGE_ENGINE_SOURCES}
)
target_link_libraries(rules_guard_validation PRIVATE
    arbitrage_engine_options
    OpenSSL::SSL
    OpenSSL::Crypto
    simdjson
    Threads::Threads
)
target_compile_options(rules_guard_validation PRIVATE
    $<$<CONFIG:Release>:-O3 -march=native -DNDEBUG>
    $<$<CONFIG:Debug>:-g -O0>
)
if(isIpoSupported)
    set_property(TARGET rules_guard_validation
                 PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
endif()
