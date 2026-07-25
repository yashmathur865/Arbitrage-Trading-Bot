#include "book/inc/ThreeSymbolBook.hpp"

namespace arbitrage::book {

// ---------------------------------------------------------------------------
// Constructor — stamps each sub-book with its correct SymbolId.
// ---------------------------------------------------------------------------

ThreeSymbolBook::ThreeSymbolBook() noexcept
{
    books_[static_cast<std::size_t>(arbitrage::exchange::SymbolId::BtcUsdt)]
        .reset(arbitrage::exchange::SymbolId::BtcUsdt);
    books_[static_cast<std::size_t>(arbitrage::exchange::SymbolId::EthUsdt)]
        .reset(arbitrage::exchange::SymbolId::EthUsdt);
    books_[static_cast<std::size_t>(arbitrage::exchange::SymbolId::EthBtc)]
        .reset(arbitrage::exchange::SymbolId::EthBtc);
}

// ---------------------------------------------------------------------------
// applyDepthUpdate
// ---------------------------------------------------------------------------

void ThreeSymbolBook::applyDepthUpdate(
    const arbitrage::exchange::DepthUpdate& update) noexcept
{
    const std::size_t symbolIndex = static_cast<std::size_t>(update.symbolId);
    if (symbolIndex < kSymbolCount) [[likely]]
    {
        books_[symbolIndex].applyDepthUpdate(update);
    }
    // Out-of-range symbolId (e.g. SymbolId::Count or a corrupted frame) is
    // silently dropped — the same no-op behaviour as isSynchronized == 0.
}

// ---------------------------------------------------------------------------
// resetAll
// ---------------------------------------------------------------------------

void ThreeSymbolBook::resetAll() noexcept
{
    books_[static_cast<std::size_t>(arbitrage::exchange::SymbolId::BtcUsdt)].reset();
    books_[static_cast<std::size_t>(arbitrage::exchange::SymbolId::EthUsdt)].reset();
    books_[static_cast<std::size_t>(arbitrage::exchange::SymbolId::EthBtc)].reset();
}

}  // namespace arbitrage::book
