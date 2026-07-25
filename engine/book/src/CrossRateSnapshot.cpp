#include "book/inc/CrossRateSnapshot.hpp"

namespace arbitrage::book {

CrossRateSnapshot captureFromBook(const ThreeSymbolBook& tripleBook) noexcept
{
    CrossRateSnapshot snapshot;

    snapshot.captureTimestampTicks = arbitrage::harness::readCurrentTimestamp().ticks;

    const OrderBook& btcUsdtBook =
        tripleBook.bookForSymbol(arbitrage::exchange::SymbolId::BtcUsdt);
    const OrderBook& ethUsdtBook =
        tripleBook.bookForSymbol(arbitrage::exchange::SymbolId::EthUsdt);
    const OrderBook& ethBtcBook  =
        tripleBook.bookForSymbol(arbitrage::exchange::SymbolId::EthBtc);

    snapshot.btcUsdtBestBidPriceTicks   = btcUsdtBook.bestBidPriceTicks();
    snapshot.btcUsdtBestAskPriceTicks   = btcUsdtBook.bestAskPriceTicks();
    snapshot.btcUsdtBestBidQuantityLots = btcUsdtBook.bestBidQuantityLots();
    snapshot.btcUsdtBestAskQuantityLots = btcUsdtBook.bestAskQuantityLots();

    snapshot.ethUsdtBestBidPriceTicks   = ethUsdtBook.bestBidPriceTicks();
    snapshot.ethUsdtBestAskPriceTicks   = ethUsdtBook.bestAskPriceTicks();
    snapshot.ethUsdtBestBidQuantityLots = ethUsdtBook.bestBidQuantityLots();
    snapshot.ethUsdtBestAskQuantityLots = ethUsdtBook.bestAskQuantityLots();

    snapshot.ethBtcBestBidPriceTicks    = ethBtcBook.bestBidPriceTicks();
    snapshot.ethBtcBestAskPriceTicks    = ethBtcBook.bestAskPriceTicks();
    snapshot.ethBtcBestBidQuantityLots  = ethBtcBook.bestBidQuantityLots();
    snapshot.ethBtcBestAskQuantityLots  = ethBtcBook.bestAskQuantityLots();

    // Synchronized when every best bid and ask price is non-zero.
    // bestBidPriceTicks() / bestAskPriceTicks() return 0 when the book has no
    // levels, so checking the already-stored snapshot fields reuses values
    // already in registers and avoids 6 redundant bidCount_/askCount_ reads.
    snapshot.allSymbolsSynchronized =
        (snapshot.btcUsdtBestBidPriceTicks > 0) && (snapshot.btcUsdtBestAskPriceTicks > 0) &&
        (snapshot.ethUsdtBestBidPriceTicks > 0) && (snapshot.ethUsdtBestAskPriceTicks > 0) &&
        (snapshot.ethBtcBestBidPriceTicks  > 0) && (snapshot.ethBtcBestAskPriceTicks  > 0);

    return snapshot;
}

}  // namespace arbitrage::book
