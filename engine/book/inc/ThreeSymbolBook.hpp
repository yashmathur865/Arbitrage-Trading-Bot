#pragma once

// ThreeSymbolBook.hpp — maintains three OrderBook instances for the three
// triangular-arbitrage symbols: BtcUsdt, EthUsdt, and EthBtc.
//
// Routes each DepthUpdate to the correct OrderBook by its SymbolId.
// All books are value members — no heap allocation.
// Implementation in ThreeSymbolBook.cpp.

#include "book/inc/OrderBook.hpp"
#include "exchange/inc/BinanceTypes.hpp"

#include <cstddef>

namespace arbitrage::book {

// ---------------------------------------------------------------------------
class ThreeSymbolBook
{
public:
    // Constructs all three books and stamps each with its correct SymbolId.
    ThreeSymbolBook() noexcept;

    // Routes the update to the OrderBook identified by update.symbolId.
    // An out-of-range symbolId (e.g. SymbolId::Count) is silently dropped.
    void applyDepthUpdate(const arbitrage::exchange::DepthUpdate& update) noexcept;

    // Zeroes bid/ask counts on all three books (preserves symbolIds).
    // Called when the engine reconnects after a gap or stale snapshot.
    void resetAll() noexcept;

    // Read-only access to one symbol's book.
    // symbolId must be BtcUsdt, EthUsdt, or EthBtc (programming precondition).
    [[nodiscard]] const OrderBook&
        bookForSymbol(arbitrage::exchange::SymbolId symbolId) const noexcept
    {
        return books_[static_cast<std::size_t>(symbolId)];
    }

    // Mutable access — used by HotThread to inspect or patch the book directly.
    [[nodiscard]] OrderBook&
        bookForSymbol(arbitrage::exchange::SymbolId symbolId) noexcept
    {
        return books_[static_cast<std::size_t>(symbolId)];
    }

private:
    // Indexed by static_cast<std::size_t>(SymbolId):
    //   [0] = BtcUsdt,  [1] = EthUsdt,  [2] = EthBtc
    static constexpr std::size_t kSymbolCount =
        static_cast<std::size_t>(arbitrage::exchange::SymbolId::Count);

    OrderBook books_[kSymbolCount];
};

}  // namespace arbitrage::book
