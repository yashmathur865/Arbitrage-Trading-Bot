#pragma once

// EngineJsonConfig.hpp — load all engine parameters from a JSON config file.
//
// Python injects /tmp/arbitrage_engine_config.json at engine startup so the
// C++ engine can be configured without recompilation.
//
// Format:
//   {
//     "logging": { "logOutputPath": "/tmp/arbitrage.log",
//                  "recordingOutputDirectory": "/tmp/" },
//     "threading": { "ioThreadCoreIndex": 2,
//                    "hotThreadCoreIndex": 4,
//                    "orderIoThreadCoreIndex": 6 },
//     "strategy":  { "maximumNotionalUsdt": 100.0,
//                    "feePerLegBasisPoints": 10 },
//     "risk":      { "maximumEthInventoryLots": 10000,
//                    "maximumBtcInventoryLots": 10000,
//                    "maximumDrawdownUsdt": 100.0,
//                    "maximumTradesPerMinute": 6 },
//     "broker":    { "restTimeoutMs": 5000 },
//     "telemetry": { "outputPath": "/tmp/arbitrage_telemetry.json",
//                    "intervalMs": 1000 }
//   }
//
// All fields have sensible defaults so a missing config or partial config file
// is always safe.  Implementation in EngineJsonConfig.cpp.

#include "broker/inc/KillSwitch.hpp"
#include "core/inc/Engine.hpp"

#include <cstdint>
#include <string>

namespace arbitrage::config {

// ---------------------------------------------------------------------------
struct EngineJsonConfig
{
    // Logging
    std::string logOutputPath{ "/tmp/arbitrage.log" };
    std::string recordingOutputDirectory{ "/tmp/" };

    // Threading
    int ioThreadCoreIndex{ 2 };
    int hotThreadCoreIndex{ 4 };
    int orderIoThreadCoreIndex{ 6 };

    // Strategy  (note: maximumNotionalUsdt is not yet wired; the development
    // cap lives in DepthAwareSizer::kMaximumNotionalUsdt)
    double maximumNotionalUsdt{ 100.0 };
    int    feePerLegBasisPoints{ 10 };

    // Risk limits.  Inventory limits are lots at the LEGACY scales
    // (10000 = 1 ETH, 100000 = 1 BTC); toRiskLimits() converts them to the active scales.
    int64_t  maximumEthInventoryLots{ 10'000LL };
    int64_t  maximumBtcInventoryLots{ 10'000LL };
    double   maximumDrawdownUsdt{ 100.0 };
    uint32_t maximumTradesPerMinute{ 6u };

    // Broker
    int restTimeoutMs{ 5'000 };

    // Telemetry
    std::string telemetryOutputPath{ "/tmp/arbitrage_telemetry.json" };
    int         telemetryIntervalMs{ 1'000 };

    // True when loaded from a file (false = defaults only).
    bool loaded{ false };

    // -----------------------------------------------------------------------
    // Factory
    // -----------------------------------------------------------------------

    // Load from file.  On any error (missing file, parse error) returns defaults
    // with loaded=false.
    [[nodiscard]] static EngineJsonConfig loadFromFile(std::string_view path) noexcept;

    // Returns a default-filled instance (no file I/O).
    [[nodiscard]] static EngineJsonConfig defaults() noexcept;

    // -----------------------------------------------------------------------
    // Converters
    // -----------------------------------------------------------------------

    // Build an EngineConfig for Engine construction.
    [[nodiscard]] arbitrage::core::EngineConfig toEngineConfig() const noexcept;

    // Build KillSwitch::RiskLimits.
    [[nodiscard]] arbitrage::broker::KillSwitch::RiskLimits toRiskLimits() const noexcept;
};

}  // namespace arbitrage::config
