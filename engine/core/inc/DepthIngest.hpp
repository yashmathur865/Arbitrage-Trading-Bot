#pragma once

// DepthIngest.hpp — the decision logic between "bytes arrived" and "push to the
// hot ring", kept free of sockets and threads so every integrity rule can be
// tested with hand-written frames.
//
// It owns the depth parser and the three per-symbol synchronizers and answers
// one question per frame: what must the I/O thread do about it?
//
//   Ignore            not a depth frame we can read, or not yet applicable
//   Forward           in-sequence delta: push it to the hot ring
//   ReseedSymbol      the first live frame did not splice onto the snapshot:
//                     fetch a fresh snapshot for that symbol
//   ReconnectGap      sequence gap: the book missed an update
//   ReconnectTruncated  the frame carries more levels than a DepthUpdate holds
//                     and cannot be applied (applying part of it corrupts the
//                     book)
//   PrecisionLoss     the exchange quotes finer than the process precision
//
// Any "Reconnect*" / PrecisionLoss outcome means the books can no longer be
// trusted; the caller invalidates them and rebuilds the connection.
//
// Threading: I/O thread only.

#include "exchange/inc/BinanceBookSynchronizer.hpp"
#include "exchange/inc/BinanceDepthParser.hpp"
#include "exchange/inc/BinanceTypes.hpp"

#include <cstdint>
#include <span>

namespace arbitrage::core {

class DepthIngest
{
public:
    enum class Action : uint8_t
    {
        Ignore,
        Forward,
        ReseedSymbol,
        ReconnectGap,
        ReconnectTruncated,
        PrecisionLoss,
    };

    struct Outcome
    {
        Action                         action{ Action::Ignore };
        arbitrage::exchange::SymbolId  symbol{ arbitrage::exchange::SymbolId::BtcUsdt };
    };

    enum class SeedResult : uint8_t
    {
        Seeded,         // snapshot accepted: push it, then drain popSplicedUpdate()
        Retry,          // response unusable or did not splice: fetch again
        PrecisionLoss,  // snapshot finer than the process precision: do not retry
    };

    DepthIngest() = default;

    DepthIngest(const DepthIngest&)            = delete;
    DepthIngest& operator=(const DepthIngest&) = delete;

    // Parses one WebSocket text frame.  Timed separately by the caller.
    [[nodiscard]] arbitrage::exchange::ParseResult parse(
        std::span<const uint8_t>              frameBytes,
        arbitrage::exchange::DepthUpdate&     update) noexcept;

    // Decides what to do with a parsed frame.  On Forward, `update` is stamped
    // (isSynchronized, receiveTimestampTicks) and ready for the ring.
    [[nodiscard]] Outcome admit(
        arbitrage::exchange::ParseResult      parseResult,
        uint64_t                              receiveTimestampTicks,
        arbitrage::exchange::DepthUpdate&     update) noexcept;

    // Parses a REST snapshot body for `symbol` and splices the buffered stream
    // onto it.  On Seeded, `snapshotOut` is a Snapshot element for the ring.
    [[nodiscard]] SeedResult seed(
        arbitrage::exchange::SymbolId         symbol,
        std::span<const uint8_t>              restBody,
        arbitrage::exchange::DepthUpdate&     snapshotOut) noexcept;

    // Drains the deltas validated during the splice (call after Seeded).
    [[nodiscard]] bool popSplicedUpdate(
        arbitrage::exchange::SymbolId         symbol,
        arbitrage::exchange::DepthUpdate&     out) noexcept;

    void onConnected() noexcept;
    void onDisconnected() noexcept;

    [[nodiscard]] arbitrage::exchange::BinanceBookSynchronizer&
        synchronizer(arbitrage::exchange::SymbolId symbol) noexcept;

private:
    arbitrage::exchange::BinanceDepthParser parser_{};
    arbitrage::exchange::BinanceBookSynchronizer btcUsdt_{
        arbitrage::exchange::SymbolId::BtcUsdt };
    arbitrage::exchange::BinanceBookSynchronizer ethUsdt_{
        arbitrage::exchange::SymbolId::EthUsdt };
    arbitrage::exchange::BinanceBookSynchronizer ethBtc_{
        arbitrage::exchange::SymbolId::EthBtc };
};

}  // namespace arbitrage::core
