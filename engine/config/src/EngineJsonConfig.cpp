#include "config/inc/EngineJsonConfig.hpp"

#include "exchange/inc/PrecisionTable.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

namespace arbitrage::config {

// ---------------------------------------------------------------------------
// File-local helpers (strstr-based JSON extraction, no library dependency)
// ---------------------------------------------------------------------------

namespace {

// Extract a quoted string value: "key": "value"
std::string extractString(const std::string& json, const char* key) noexcept
{
    std::string search = "\"";
    search += key;
    search += "\"";
    const auto keyPos = json.find(search);
    if (keyPos == std::string::npos) return {};
    const auto colonPos = json.find(':', keyPos + search.size());
    if (colonPos == std::string::npos) return {};
    const auto openQuote = json.find('"', colonPos + 1u);
    if (openQuote == std::string::npos) return {};
    const auto closeQuote = json.find('"', openQuote + 1u);
    if (closeQuote == std::string::npos) return {};
    return json.substr(openQuote + 1u, closeQuote - openQuote - 1u);
}

// Extract a numeric value (integer or float): "key": 42 or "key": 3.14
double extractNumber(const std::string& json, const char* key, double defaultValue) noexcept
{
    std::string search = "\"";
    search += key;
    search += "\"";
    const auto keyPos = json.find(search);
    if (keyPos == std::string::npos) return defaultValue;
    const auto colonPos = json.find(':', keyPos + search.size());
    if (colonPos == std::string::npos) return defaultValue;

    // Skip whitespace after colon.
    std::size_t valuePos = colonPos + 1u;
    while (valuePos < json.size() && (json[valuePos] == ' ' || json[valuePos] == '\t' ||
           json[valuePos] == '\n' || json[valuePos] == '\r'))
        ++valuePos;

    return std::atof(json.c_str() + valuePos);
}

}  // anonymous namespace

// ---------------------------------------------------------------------------
// EngineJsonConfig
// ---------------------------------------------------------------------------

EngineJsonConfig EngineJsonConfig::defaults() noexcept
{
    return EngineJsonConfig{};
}

EngineJsonConfig EngineJsonConfig::loadFromFile(std::string_view path) noexcept
{
    EngineJsonConfig config;

    std::ifstream file{ std::string{ path } };
    if (!file.is_open())
    {
        std::fprintf(stderr, "[EngineJsonConfig] Config not found at %.*s — using defaults.\n",
                     static_cast<int>(path.size()), path.data());
        return config;
    }

    std::ostringstream buffer;
    buffer << file.rdbuf();
    const std::string json = buffer.str();

    if (json.empty())
    {
        std::fprintf(stderr, "[EngineJsonConfig] Config file is empty — using defaults.\n");
        return config;
    }

    // Logging
    const std::string logPath = extractString(json, "logOutputPath");
    if (!logPath.empty()) config.logOutputPath = logPath;

    const std::string recDir = extractString(json, "recordingOutputDirectory");
    if (!recDir.empty()) config.recordingOutputDirectory = recDir;

    // Threading
    const double ioCore = extractNumber(json, "ioThreadCoreIndex", -1.0);
    if (ioCore >= 0) config.ioThreadCoreIndex = static_cast<int>(ioCore);

    const double hotCore = extractNumber(json, "hotThreadCoreIndex", -1.0);
    if (hotCore >= 0) config.hotThreadCoreIndex = static_cast<int>(hotCore);

    const double orderCore = extractNumber(json, "orderIoThreadCoreIndex", -1.0);
    if (orderCore >= 0) config.orderIoThreadCoreIndex = static_cast<int>(orderCore);

    // Strategy
    const double notional = extractNumber(json, "maximumNotionalUsdt", -1.0);
    if (notional > 0) config.maximumNotionalUsdt = notional;

    const double feeMode = extractNumber(json, "feePerLegBasisPoints", -1.0);
    if (feeMode >= 0) config.feePerLegBasisPoints = static_cast<int>(feeMode);

    // Risk
    const double maxEth = extractNumber(json, "maximumEthInventoryLots", -1.0);
    if (maxEth >= 0) config.maximumEthInventoryLots = static_cast<int64_t>(maxEth);

    const double maxBtc = extractNumber(json, "maximumBtcInventoryLots", -1.0);
    if (maxBtc >= 0) config.maximumBtcInventoryLots = static_cast<int64_t>(maxBtc);

    const double drawdown = extractNumber(json, "maximumDrawdownUsdt", -1.0);
    if (drawdown >= 0) config.maximumDrawdownUsdt = drawdown;

    const double maxTpm = extractNumber(json, "maximumTradesPerMinute", -1.0);
    if (maxTpm >= 0) config.maximumTradesPerMinute = static_cast<uint32_t>(maxTpm);

    // Broker
    const double timeout = extractNumber(json, "restTimeoutMs", -1.0);
    if (timeout > 0) config.restTimeoutMs = static_cast<int>(timeout);

    // Telemetry
    const std::string telPath = extractString(json, "outputPath");
    if (!telPath.empty()) config.telemetryOutputPath = telPath;

    const double telInterval = extractNumber(json, "intervalMs", -1.0);
    if (telInterval > 0) config.telemetryIntervalMs = static_cast<int>(telInterval);

    config.loaded = true;
    std::printf("[EngineJsonConfig] Loaded from %.*s\n",
                static_cast<int>(path.size()), path.data());
    return config;
}

// ---------------------------------------------------------------------------
// Converters
// ---------------------------------------------------------------------------

arbitrage::core::EngineConfig EngineJsonConfig::toEngineConfig() const noexcept
{
    arbitrage::core::EngineConfig ec;
    ec.logOutputPath            = logOutputPath;
    ec.recordingOutputDirectory = recordingOutputDirectory;
    ec.ioThreadCoreIndex        = ioThreadCoreIndex;
    ec.hotThreadCoreIndex       = hotThreadCoreIndex;
    return ec;
}

arbitrage::broker::KillSwitch::RiskLimits EngineJsonConfig::toRiskLimits() const noexcept
{
    using arbitrage::exchange::kLegacyPrecision;
    using arbitrage::exchange::precision;

    arbitrage::broker::KillSwitch::RiskLimits limits;

    // The configured lot counts are expressed at the legacy scales (10000 = 1 ETH,
    // 100000 = 1 BTC); convert them to the active scales so a finer exchange step
    // never silently tightens or loosens an operator's limit.
    limits.maximumEthInventoryLots = static_cast<int64_t>(
        static_cast<__int128>(maximumEthInventoryLots) * precision().ethLot / kLegacyPrecision.ethLot);
    limits.maximumBtcInventoryLots = static_cast<int64_t>(
        static_cast<__int128>(maximumBtcInventoryLots) * precision().btcLot / kLegacyPrecision.btcLot);

    // USDT -> USDT ticks at the active scale.
    limits.maximumDrawdownUsdtTicks =
        static_cast<int64_t>(maximumDrawdownUsdt * static_cast<double>(precision().usdt));
    limits.maximumTradesPerMinute   = maximumTradesPerMinute;
    return limits;
}

}  // namespace arbitrage::config
