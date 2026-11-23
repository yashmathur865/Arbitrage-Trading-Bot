#pragma once

// PrecisionTable.hpp — the engine's fixed-point scales, chosen once per process.
//
// Every price and quantity in the engine is an integer count of a power-of-ten
// unit.  Four scales cover the whole model:
//
//   usdt        U   USDT amounts: BTCUSDT and ETHUSDT price ticks, USDT notionals,
//                   USDT quote amounts, PnL, balances.
//   ethBtcPrice Q   ETHBTC price ticks (BTC per ETH).
//   ethLot      E   ETH quantity lots: ETHUSDT and ETHBTC base quantity.
//   btcLot      B   BTC quantity lots: BTCUSDT base quantity.
//
// Fill amounts of the ETHBTC quote asset (BTC) are held at a fixed 1e-8 scale,
// kBtcAmountScale, independent of the table: they are money, not order sizes, and
// rounding them to a lot would distort PnL by more than a trade's expected profit.
// They convert to BTC lots (rounding down) only where an order quantity is needed.
//
// The table is derived from the exchange's live tickSize/stepSize at startup
// (ExchangeRules.hpp) and is immutable for the life of the process.  If the
// exchange later changes its rules the guard shuts the engine down and the
// supervisor restarts it, which re-derives the table.  Nothing ever swaps a
// scale while threads are running.
//
// Each scale is 10^max(legacy decimals, live decimals), so the table only ever
// grows finer than today's values: a coarser exchange step keeps today's units
// (and is enforced separately as an order *increment*), a finer one raises the
// scale so nothing is truncated.  Scales are capped at 10^8 because Binance spot
// quotes at most 8 decimals.
//
// Defaults equal the previous hardcoded constants, so offline simulation, replay
// and unit tests are unchanged until a table is installed.

#include "exchange/inc/BinanceTypes.hpp"
#include "exchange/inc/DecimalString.hpp"

#include <atomic>
#include <cstdint>

namespace arbitrage::exchange {

inline constexpr int kMaxScaleDecimals = 8;

// Scale of BTC amounts that are money (ETHBTC fill quote amounts): Binance's
// maximum precision, so a fill amount is never rounded.
inline constexpr int64_t kBtcAmountScale = 100'000'000LL;

struct PrecisionTable
{
    int64_t usdt{ 100LL };
    int64_t ethBtcPrice{ 1'000'000LL };
    int64_t ethLot{ 10'000LL };
    int64_t btcLot{ 100'000LL };

    [[nodiscard]] constexpr int64_t priceFactor(SymbolId symbol) const noexcept
    {
        switch (symbol)
        {
            case SymbolId::BtcUsdt:
            case SymbolId::EthUsdt: return usdt;
            case SymbolId::EthBtc:  return ethBtcPrice;
            default:                return 0;
        }
    }

    [[nodiscard]] constexpr int64_t quantityFactor(SymbolId symbol) const noexcept
    {
        switch (symbol)
        {
            case SymbolId::BtcUsdt: return btcLot;
            case SymbolId::EthUsdt:
            case SymbolId::EthBtc:  return ethLot;
            default:                return 0;
        }
    }

    // Scale of OrderResult::cumulativeQuoteQuantityTicks: the quote asset of the
    // symbol (USDT ticks for the USDT pairs, fixed 1e-8 BTC amounts for ETHBTC).
    [[nodiscard]] constexpr int64_t quoteFactor(SymbolId symbol) const noexcept
    {
        switch (symbol)
        {
            case SymbolId::BtcUsdt:
            case SymbolId::EthUsdt: return usdt;
            case SymbolId::EthBtc:  return kBtcAmountScale;
            default:                return 0;
        }
    }

    [[nodiscard]] constexpr bool isValid() const noexcept
    {
        const auto scaleOk = [](int64_t factor) {
            const int places = decimalPlacesOfFactor(factor);
            return places >= 0 && places <= kMaxScaleDecimals;
        };
        return scaleOk(usdt) && scaleOk(ethBtcPrice) && scaleOk(ethLot) && scaleOk(btcLot);
    }

    [[nodiscard]] constexpr bool operator==(const PrecisionTable& other) const noexcept
    {
        return usdt == other.usdt && ethBtcPrice == other.ethBtcPrice &&
               ethLot == other.ethLot && btcLot == other.btcLot;
    }
};

// The scales the engine shipped with (BTCUSDT/ETHUSDT 0.01, ETHBTC 1e-6,
// ETH step 1e-4, BTC step 1e-5).  Default active table.
inline constexpr PrecisionTable kLegacyPrecision{ 100LL, 1'000'000LL, 10'000LL, 100'000LL };

static_assert(kLegacyPrecision.isValid());

namespace detail {
inline std::atomic<const PrecisionTable*> gActivePrecision{ &kLegacyPrecision };
}  // namespace detail

// Hot-path accessor: one acquire load.  Valid for the whole process lifetime.
[[nodiscard]] inline const PrecisionTable& precision() noexcept
{
    return *detail::gActivePrecision.load(std::memory_order_acquire);
}

// Installs the process-wide table.  Call once at startup, before any thread that
// reads precision() is started.  Idempotent for an equal table; returns false
// (and changes nothing) if the table is invalid or a different one is already
// installed — a different table means a restart is required.
[[nodiscard]] bool installPrecision(const PrecisionTable& table) noexcept;

// True once installPrecision() has succeeded.
[[nodiscard]] bool isPrecisionInstalled() noexcept;

namespace test_support {

// Temporarily replaces the active table; restores the previous one on destruction.
// Not thread-safe: use only while no engine threads are running.
class ScopedPrecision
{
public:
    explicit ScopedPrecision(const PrecisionTable& table) noexcept;
    ~ScopedPrecision();
    ScopedPrecision(const ScopedPrecision&)            = delete;
    ScopedPrecision& operator=(const ScopedPrecision&) = delete;

private:
    const PrecisionTable* previous_;
    PrecisionTable        storage_;
};

}  // namespace test_support

}  // namespace arbitrage::exchange
