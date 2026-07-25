#include "book/inc/BookChecksum.hpp"

namespace arbitrage::book {

BookChecksum computeChecksum(const OrderBook& book) noexcept
{
    BookChecksum checksum;
    checksum.bidLevelCount = book.bidLevelCount();
    checksum.askLevelCount = book.askLevelCount();

    for (uint32_t levelIndex = 0u; levelIndex < checksum.bidLevelCount; ++levelIndex)
    {
        checksum.bidWeightedSum +=
            book.bidLevel(levelIndex).priceTicks *
            book.bidLevel(levelIndex).quantityLots;
    }

    for (uint32_t levelIndex = 0u; levelIndex < checksum.askLevelCount; ++levelIndex)
    {
        checksum.askWeightedSum +=
            book.askLevel(levelIndex).priceTicks *
            book.askLevel(levelIndex).quantityLots;
    }

    return checksum;
}

}  // namespace arbitrage::book
