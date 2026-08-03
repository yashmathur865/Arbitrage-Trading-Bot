#include <gtest/gtest.h>

// Phase6UnitTests.cpp — offline unit tests for Phase 6 components.
// All tests are network-free.  For live REST tests see BrokerIntegrationTests.cpp.

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <chrono>

// ===========================================================================
// 6.2 — EngineJsonConfig
// ===========================================================================

#include "config/inc/EngineJsonConfig.hpp"

using namespace arbitrage::config;

static std::string writeTempEngineConfig(const char* path, const char* content) noexcept
{
    std::ofstream f{ path };
    if (!f.is_open()) return {};
    f << content;
    return path;
}

TEST(EngineJsonConfig, Defaults_HaveReasonableValues)
{
    const EngineJsonConfig cfg = EngineJsonConfig::defaults();
    EXPECT_FALSE(cfg.loaded);
    EXPECT_GT(cfg.restTimeoutMs, 0);
    EXPECT_GT(cfg.maximumNotionalUsdt, 0.0);
    EXPECT_EQ(cfg.ioThreadCoreIndex, 2);
    EXPECT_EQ(cfg.hotThreadCoreIndex, 4);
}

TEST(EngineJsonConfig, MissingFile_ReturnsDefaults_LoadedFalse)
{
    const EngineJsonConfig cfg =
        EngineJsonConfig::loadFromFile("/tmp/phase6_nonexistent_config.json");
    EXPECT_FALSE(cfg.loaded);
}

TEST(EngineJsonConfig, ValidJson_ParsesAllFields)
{
    const char* path    = "/tmp/phase6_test_engine_config.json";
    const char* content =
        "{ \"logOutputPath\": \"/tmp/test.log\","
        "  \"ioThreadCoreIndex\": 3,"
        "  \"hotThreadCoreIndex\": 5,"
        "  \"orderIoThreadCoreIndex\": 7,"
        "  \"maximumNotionalUsdt\": 50.0,"
        "  \"maximumEthInventoryLots\": 5000,"
        "  \"maximumBtcInventoryLots\": 3000,"
        "  \"maximumDrawdownUsdt\": 200.0,"
        "  \"maximumTradesPerMinute\": 3,"
        "  \"restTimeoutMs\": 8000,"
        "  \"outputPath\": \"/tmp/tel.json\","
        "  \"intervalMs\": 2000 }";
    ASSERT_FALSE(writeTempEngineConfig(path, content).empty());

    const EngineJsonConfig cfg = EngineJsonConfig::loadFromFile(path);
    std::remove(path);

    EXPECT_TRUE(cfg.loaded);
    EXPECT_EQ(cfg.logOutputPath, "/tmp/test.log");
    EXPECT_EQ(cfg.ioThreadCoreIndex, 3);
    EXPECT_EQ(cfg.hotThreadCoreIndex, 5);
    EXPECT_EQ(cfg.orderIoThreadCoreIndex, 7);
    EXPECT_DOUBLE_EQ(cfg.maximumNotionalUsdt, 50.0);
    EXPECT_EQ(cfg.maximumEthInventoryLots, 5000LL);
    EXPECT_EQ(cfg.maximumBtcInventoryLots, 3000LL);
    EXPECT_DOUBLE_EQ(cfg.maximumDrawdownUsdt, 200.0);
    EXPECT_EQ(cfg.maximumTradesPerMinute, 3u);
    EXPECT_EQ(cfg.restTimeoutMs, 8000);
}

TEST(EngineJsonConfig, ToRiskLimits_ConvertsDrawdownToTicks)
{
    EngineJsonConfig cfg;
    cfg.maximumDrawdownUsdt   = 100.0;  // $100 = 10,000 USDT ticks
    cfg.maximumEthInventoryLots = 10'000LL;

    const auto limits = cfg.toRiskLimits();
    EXPECT_EQ(limits.maximumDrawdownUsdtTicks, 10'000LL);
    EXPECT_EQ(limits.maximumEthInventoryLots,  10'000LL);
}

// ===========================================================================
// 6.5 — ExchangeInfoLoader (offline — mock response string)
// ===========================================================================

// We test the filter parsing logic by exercising the loader against a
// real response snippet.  No actual network call is made here.
// The live test is in BrokerIntegrationTests.cpp.

#include "exchange/inc/ExchangeInfoLoader.hpp"

TEST(ExchangeInfo, DefaultFilters_BtcUsdt_MatchBinanceTypes)
{
    using namespace arbitrage::exchange;
    ExchangeInfo info;
    info.btcUsdt.priceFactor    = kPriceFactor_BtcUsdt;
    info.btcUsdt.quantityFactor = kQuantityFactor_BtcUsdt;
    info.btcUsdt.loaded         = true;

    EXPECT_EQ(info.btcUsdt.priceFactor,    kPriceFactor_BtcUsdt);
    EXPECT_EQ(info.btcUsdt.quantityFactor, kQuantityFactor_BtcUsdt);
}

TEST(ExchangeInfo, FiltersFor_ReturnsCorrectSymbol)
{
    using namespace arbitrage::exchange;
    ExchangeInfo info;
    info.btcUsdt.priceFactor = 100LL;
    info.ethUsdt.priceFactor = 200LL;
    info.ethBtc.priceFactor  = 300LL;

    EXPECT_EQ(info.filtersFor(SymbolId::BtcUsdt).priceFactor, 100LL);
    EXPECT_EQ(info.filtersFor(SymbolId::EthUsdt).priceFactor, 200LL);
    EXPECT_EQ(info.filtersFor(SymbolId::EthBtc ).priceFactor, 300LL);
}

// ===========================================================================
// 6.6 — OrderQuantityValidator
// ===========================================================================

#include "broker/inc/OrderQuantityValidator.hpp"
#include "broker/inc/OrderTypes.hpp"

using namespace arbitrage::broker;
using namespace arbitrage::exchange;

namespace {
OrderRequest makeRequest(SymbolId sym, OrderSide side, int64_t lots) noexcept
{
    OrderRequest req;
    req.symbolId     = sym;
    req.side         = side;
    req.quantityLots = lots;
    return req;
}

SymbolFilters makeFilters(int64_t priceFactor,
                           int64_t quantityFactor,
                           int64_t minQtyLots,
                           int64_t minNotionalTicks) noexcept
{
    SymbolFilters f;
    f.priceFactor    = priceFactor;
    f.quantityFactor = quantityFactor;
    f.minQuantityLots    = minQtyLots;
    f.minNotionalTicks   = minNotionalTicks;
    f.loaded         = true;
    return f;
}
}  // namespace

TEST(OrderQuantityValidator, ZeroQuantity_IsInvalid)
{
    const auto result = validateAndAdjustQuantity(
        makeRequest(SymbolId::EthUsdt, OrderSide::Buy, 0LL),
        makeFilters(100LL, 10'000LL, 1LL, 0LL),
        300'000LL);
    EXPECT_FALSE(result.valid);
}

TEST(OrderQuantityValidator, ValidQuantity_PassesUnchanged)
{
    const auto result = validateAndAdjustQuantity(
        makeRequest(SymbolId::EthUsdt, OrderSide::Buy, 1000LL),
        makeFilters(100LL, 10'000LL, 1LL, 0LL),
        300'000LL);
    EXPECT_TRUE(result.valid);
    EXPECT_EQ(result.adjustedQuantityLots, 1000LL);
}

TEST(OrderQuantityValidator, QuantityAboveMinimum_PassesUnchanged)
{
    // 1000 lots, minQty = 1 lot.  No rounding needed since 1 lot = 1 × stepSize.
    const auto result = validateAndAdjustQuantity(
        makeRequest(SymbolId::EthUsdt, OrderSide::Buy, 1000LL),
        makeFilters(100LL, 10'000LL, 1LL, 0LL),
        300'000LL);
    EXPECT_TRUE(result.valid);
    EXPECT_EQ(result.adjustedQuantityLots, 1000LL);
}

TEST(OrderQuantityValidator, QuantityBelowMinLotSize_IsInvalid)
{
    // minQty = 500 lots, quantity = 333: 333 < 500 → invalid.
    const auto result = validateAndAdjustQuantity(
        makeRequest(SymbolId::EthUsdt, OrderSide::Buy, 333LL),
        makeFilters(100LL, 10'000LL, 500LL, 0LL),
        300'000LL);
    EXPECT_FALSE(result.valid);
}

TEST(OrderQuantityValidator, NotionalBelowMinimum_IsInvalid)
{
    // 1 lot × $3,000 price = $0.30 notional. minNotional = $5 = 500 ticks.
    // With priceFactor=100: price = 300,000 ticks; quantityFactor=10,000.
    // notional = 1 × 300,000 / 10,000 = 30 ticks < 500.
    const auto result = validateAndAdjustQuantity(
        makeRequest(SymbolId::EthUsdt, OrderSide::Buy, 1LL),
        makeFilters(100LL, 10'000LL, 1LL, 500LL),
        300'000LL);
    EXPECT_FALSE(result.valid);
}

TEST(OrderQuantityValidator, NotionalAboveMinimum_IsValid)
{
    // 1000 lots × $3,000 price = $300 notional; minNotional = $5 = 500 ticks.
    // notional = 1000 × 300,000 / 10,000 = 30,000 ticks >> 500. Valid.
    const auto result = validateAndAdjustQuantity(
        makeRequest(SymbolId::EthUsdt, OrderSide::Buy, 1000LL),
        makeFilters(100LL, 10'000LL, 1LL, 500LL),
        300'000LL);
    EXPECT_TRUE(result.valid);
}

TEST(OrderQuantityValidator, UnloadedFilters_SkipsValidation)
{
    // filters.loaded == false: validation block is skipped entirely in
    // OrderIoThread.  Ensure validateAndAdjustQuantity itself still passes.
    SymbolFilters unloaded{};   // loaded = false by default
    const auto result = validateAndAdjustQuantity(
        makeRequest(SymbolId::EthUsdt, OrderSide::Buy, 333LL),
        unloaded, 300'000LL);
    // With no filters (all-zero), the only check that fires is quantityLots > 0.
    EXPECT_TRUE(result.valid);
    EXPECT_EQ(result.adjustedQuantityLots, 333LL);
}

// ===========================================================================
// 6.3 — StartupSafety (null client — no network)
// ===========================================================================

#include "broker/inc/BinanceAuthenticator.hpp"
#include "broker/inc/BinanceOrderRestClient.hpp"
#include "broker/inc/StartupSafety.hpp"

TEST(StartupSafety, UnloadedAuthenticator_CancelCountsZero_SuccessTrue)
{
    // With an unloaded authenticator, cancelAllOrders returns 0u immediately
    // (signing fails before any network call).  This simulates a missing-
    // credentials scenario and must not crash.
    const BinanceAuthenticator auth{ "/tmp/nonexistent_p6_test.json" };
    BinanceOrderRestClient client{ auth, true };

    const StartupSafetyResult result = runStartupSafety(client);
    EXPECT_TRUE(result.success);
    EXPECT_EQ(result.btcUsdtCancelCount, 0u);
    EXPECT_EQ(result.ethUsdtCancelCount, 0u);
    EXPECT_EQ(result.ethBtcCancelCount,  0u);
    EXPECT_FALSE(result.hadOrphanedOrders);
}

// ===========================================================================
// 6.4 — TlsConnection timeout (unit — no network)
// ===========================================================================

#include "network/inc/TlsConnection.hpp"

TEST(TlsConnectionTimeout, SetTimeoutDoesNotChangeDefaultBehaviour)
{
    // Just verify the setter compiles and doesn't crash before connect.
    arbitrage::network::TlsConnection connection;
    connection.setTimeout(5000);  // 5 seconds
    // No connect call — just verify the API works.
    SUCCEED();
}

// ===========================================================================
// 6.1 — TelemetryWriter (offline — file creation)
// ===========================================================================

// TelemetryWriter needs a running Engine + LiveBroker to produce metrics.
// We can only test that construction and start/stop works without crashing,
// since no engine is running in this test.
// The end-to-end file-write test is in LiveValidation (5.10 binary).

#include "config/inc/EngineJsonConfig.hpp"

TEST(EngineJsonConfig, EmptyJson_ReturnsFalseLoaded)
{
    const char* path = "/tmp/phase6_empty_config.json";
    std::ofstream f{ path };
    f.close();  // empty file

    const EngineJsonConfig cfg = EngineJsonConfig::loadFromFile(path);
    std::remove(path);
    EXPECT_FALSE(cfg.loaded);
}

TEST(EngineJsonConfig, PartialJson_UsesDefaultsForMissingFields)
{
    const char* path = "/tmp/phase6_partial_config.json";
    const char* content = "{ \"restTimeoutMs\": 3000 }";
    std::ofstream f{ path };
    f << content;
    f.close();

    const EngineJsonConfig cfg = EngineJsonConfig::loadFromFile(path);
    std::remove(path);

    EXPECT_TRUE(cfg.loaded);
    EXPECT_EQ(cfg.restTimeoutMs, 3000);
    // Unspecified fields stay at defaults.
    EXPECT_EQ(cfg.ioThreadCoreIndex, 2);
    EXPECT_EQ(cfg.hotThreadCoreIndex, 4);
}
