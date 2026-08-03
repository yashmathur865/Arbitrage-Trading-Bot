#pragma once

// UserDataStreamClient.hpp — subscribe to real-time order fill push notifications.
//
// Connects to wss://stream.binance.com:9443/ws/<listenKey> and delivers
// executionReport events to a caller-supplied callback.
//
// Each executionReport represents one order state transition (NEW, PARTIALLY_FILLED,
// FILLED, CANCELLED, REJECTED).  The `clientOrderId` field in the report matches
// the OrderRequest::clientOrderId that was submitted.
//
// Threading model:
//   Runs on its own background thread (separate from OrderIoThread and hot thread).
//   The callback is invoked from that thread — keep it fast and lock-free.
//
// Implementation in UserDataStreamClient.cpp.

#include "broker/inc/OrderTypes.hpp"
#include "broker/inc/ListenKeyManager.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>

namespace arbitrage::broker {

// ---------------------------------------------------------------------------
class UserDataStreamClient
{
public:
    using FillCallback = std::function<void(const OrderResult&)>;

    // broker may be nullptr — callback is called only when non-null.
    UserDataStreamClient(const ListenKeyManager& keyManager,
                         bool                    useTestnet,
                         FillCallback            onFill = nullptr);
    ~UserDataStreamClient() noexcept;

    // Connect, subscribe, and begin reading fill notifications in the background.
    void start(int coreIndex = -1) noexcept;  // coreIndex = -1: no pinning

    // Signal the background thread to stop and wait for it to join.
    void stop() noexcept;

    [[nodiscard]] bool isConnected() const noexcept;
    [[nodiscard]] uint64_t totalFillsReceived() const noexcept;

private:
    const ListenKeyManager& keyManager_;
    bool                    useTestnet_;
    FillCallback            onFill_;
    std::atomic<bool>       connected_{ false };
    std::atomic<bool>       shouldStop_{ false };
    std::atomic<uint64_t>   totalFillsReceived_{ 0u };
    std::thread             thread_{};

    void readLoop() noexcept;
    void processMessage(const char* messageData, std::size_t messageLength) noexcept;
};

}  // namespace arbitrage::broker
