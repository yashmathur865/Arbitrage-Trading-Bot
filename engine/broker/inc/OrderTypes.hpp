#pragma once

// OrderTypes.hpp — POD types for Binance order submission and receipt.
//
// These types flow between the hot thread (which signals the TriangularOpportunity),
// the OrderIoThread (which signs and sends), and the LegRiskStateMachine (which
// tracks per-attempt state).
//
// All types are trivially copyable so they can live in SPSC rings without
// copy-constructor overhead.  No heap allocation, no virtual dispatch.
//
// Header-only: POD types only.  No .cpp.

#include "exchange/inc/BinanceTypes.hpp"

#include <cstdint>
#include <type_traits>

namespace arbitrage::broker {

// ---------------------------------------------------------------------------
// Order side and status enums
// ---------------------------------------------------------------------------

enum class OrderSide : uint8_t
{
    Buy  = 0,
    Sell = 1,
};

enum class OrderStatus : uint8_t
{
    New,             // acknowledged by exchange, not yet filled
    PartiallyFilled, // some quantity executed, remainder pending
    Filled,          // fully executed
    Cancelled,       // successfully cancelled (or expired by exchange)
    Rejected,        // rejected by exchange before any execution
    Expired,         // GTC order expired or GTD order timed out
    LocalError,      // request never reached exchange (signing/network failure)
};

// ---------------------------------------------------------------------------
// OrderRequest — what the hot thread/LegRiskStateMachine puts in the ring.
// ---------------------------------------------------------------------------

struct OrderRequest
{
    arbitrage::exchange::SymbolId symbolId{ arbitrage::exchange::SymbolId::BtcUsdt };
    OrderSide                     side{ OrderSide::Buy };
    int64_t                       quantityLots{ 0 };  // symbol quantity-tick units
    uint64_t                      clientOrderId{ 0u }; // rdtsc-stamped; unique per request
};

static_assert(std::is_trivially_copyable_v<OrderRequest>,
    "OrderRequest must be trivially copyable for SPSC ring transport");

// ---------------------------------------------------------------------------
// OrderFill — one partial or full fill within an OrderResult.
//
// Binance rarely returns more than 4 fills per market order, but 8 is a
// safe upper bound for highly fragmented books.
// ---------------------------------------------------------------------------

struct OrderFill
{
    int64_t  filledQuantityLots{ 0 };   // partial fill quantity
    int64_t  fillPriceTicks{ 0 };       // price at which this fill executed
    int64_t  commissionLots{ 0 };       // fee in BNB lots (if BNB discount active)
                                         // or in quote-asset ticks otherwise
};

static_assert(std::is_trivially_copyable_v<OrderFill>);
static_assert(sizeof(OrderFill) == 24u,
    "OrderFill must be exactly 24 bytes (3 × int64_t)");

// ---------------------------------------------------------------------------
// OrderResult — the full exchange response, returned to LegRiskStateMachine.
//
// Layout (256 bytes):
//   offset  0: exchangeOrderId                (uint64_t,  8)
//   offset  8: clientOrderId                  (uint64_t,  8)
//   offset 16: status                         (uint8_t,   1)
//   offset 17: flags                          (uint8_t,   1)  OrderResultFlags bits
//   offset 18: [2 bytes padding]
//   offset 20: exchangeErrorCode              (int32_t,   4)  Binance "code", 0 if none
//   offset 24: executedQuantityLots            (int64_t,   8)
//   offset 32: cumulativeQuoteQuantityTicks    (int64_t,   8)
//   offset 40: avgFillPriceTicks               (int64_t,   8)
//   offset 48: fillCount                       (uint32_t,  4)
//   offset 52: [4 bytes padding]
//   offset 56: fills[8]                        (8×24 = 192 bytes)
//   offset 248: transactionTimestampMs         (uint64_t,  8)
//   total: 256 bytes
// ---------------------------------------------------------------------------

static constexpr uint32_t kMaxFillsPerOrder = 8u;

// Bits in OrderResult::flags.
enum OrderResultFlags : uint8_t
{
    kResultInexactQuantity = 1u << 0,   // executedQty had digits finer than the precision scale
    kResultFilterRejection = 1u << 1,   // exchange rejected the order on a trading-rule filter
};

struct OrderResult
{
    uint64_t    exchangeOrderId{ 0u };
    uint64_t    clientOrderId{ 0u };
    OrderStatus status{ OrderStatus::LocalError };
    uint8_t     flags{ 0u };
    int32_t     exchangeErrorCode{ 0 };

    int64_t  executedQuantityLots{ 0 };
    int64_t  cumulativeQuoteQuantityTicks{ 0 };  // total USDT/BTC spent or received
    int64_t  avgFillPriceTicks{ 0 };

    uint32_t fillCount{ 0u };
    OrderFill fills[kMaxFillsPerOrder]{};

    uint64_t transactionTimestampMs{ 0u };  // exchange-side Unix timestamp
};

static_assert(std::is_trivially_copyable_v<OrderResult>,
    "OrderResult must be trivially copyable for SPSC ring transport");

static_assert(sizeof(OrderResult) == 256u,
    "OrderResult must be exactly 256 bytes");

}  // namespace arbitrage::broker
