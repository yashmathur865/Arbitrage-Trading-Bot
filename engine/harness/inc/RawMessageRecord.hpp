#pragma once

// RawMessageRecord.hpp — fixed-size container for one inbound market message.
//
// Every WebSocket frame received from the exchange is wrapped in one of these
// and pushed into the MarketDataRecorder ring.  The record is trivially copyable
// so it can live inside an SpscRing with zero allocation.
//
// Binary file format: a flat sequence of RawMessageRecord structs, each
// sizeof(RawMessageRecord) bytes.  Fixed size allows O(1) random seek in replay.
//
// Truncation: messages longer than kMaximumRawMessageBytes are clipped to fit.
// The wasTruncated flag records this event; Phase A will verify it never fires
// on real Binance messages.

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace arbitrage::harness {

struct RawMessageRecord
{
    static constexpr std::size_t kMaximumRawMessageBytes = 1024u;

    uint64_t receiveTimestampTicks;            // rdtsc at the moment of receive
    int64_t  wallClockTimestampNanoseconds;    // CLOCK_REALTIME for calendar indexing
    uint32_t messageLengthBytes;              // actual bytes stored (≤ kMaximumRawMessageBytes)
    bool     wasTruncated;                    // true if original message exceeded kMaximumRawMessageBytes
    char     rawMessageBytes[kMaximumRawMessageBytes]; // raw frame bytes (not null-terminated)
};

// Guard: struct must fit within a predictable budget.
// Layout: 8 + 8 + 4 + 1 + (3 padding) + 1024 = 1048 bytes.
static_assert(sizeof(RawMessageRecord) <= 1040u + 64u,
    "RawMessageRecord exceeds the expected size budget");

// Must be trivially copyable to be stored in SpscRing.
static_assert(std::is_trivially_copyable_v<RawMessageRecord>,
    "RawMessageRecord must be trivially copyable for use in SpscRing");

}  // namespace arbitrage::harness
