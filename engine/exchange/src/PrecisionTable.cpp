#include "exchange/inc/PrecisionTable.hpp"

namespace arbitrage::exchange {

namespace {

PrecisionTable            gInstalledStorage{};
std::atomic<bool>         gInstalled{ false };

}  // namespace

bool installPrecision(const PrecisionTable& table) noexcept
{
    if (!table.isValid())
        return false;

    bool expected = false;
    if (gInstalled.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
    {
        gInstalledStorage = table;
        detail::gActivePrecision.store(&gInstalledStorage, std::memory_order_release);
        return true;
    }
    return gInstalledStorage == table;
}

bool isPrecisionInstalled() noexcept
{
    return gInstalled.load(std::memory_order_acquire);
}

namespace test_support {

ScopedPrecision::ScopedPrecision(const PrecisionTable& table) noexcept
    : previous_{ detail::gActivePrecision.load(std::memory_order_acquire) }
    , storage_{ table }
{
    detail::gActivePrecision.store(&storage_, std::memory_order_release);
}

ScopedPrecision::~ScopedPrecision()
{
    detail::gActivePrecision.store(previous_, std::memory_order_release);
}

}  // namespace test_support

}  // namespace arbitrage::exchange
