#pragma once

// ListenKeyManager.hpp — obtain and refresh the Binance User Data Stream listen key.
//
// The listen key is required to subscribe to the User Data Stream (push fill
// notifications).  It expires after 60 minutes without a keep-alive PUT.
//
// Lifecycle:
//   1. obtain()       — POST /api/v3/userDataStream → 64-char key
//   2. start()        — background thread PUTs every 30 minutes
//   3. stop()         — joins the keep-alive thread
//
// Implementation in ListenKeyManager.cpp.

#include "broker/inc/BinanceAuthenticator.hpp"

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

namespace arbitrage::broker {

// ---------------------------------------------------------------------------
class ListenKeyManager
{
public:
    ListenKeyManager(const BinanceAuthenticator& authenticator, bool useTestnet);
    ~ListenKeyManager() noexcept;

    // Fetch the listen key from Binance.
    // Returns true on success; listenKey() is populated.
    [[nodiscard]] bool obtain() noexcept;

    // Start the keep-alive background thread (sends PUT every 30 minutes).
    void start() noexcept;

    // Stop the keep-alive thread and wait for it to join.
    void stop() noexcept;

    // The current 64-char listen key string.  Empty until obtain() succeeds.
    [[nodiscard]] const std::string& listenKey() const noexcept;

private:
    const BinanceAuthenticator& authenticator_;
    bool                        useTestnet_;
    std::string                 listenKey_;
    std::atomic<bool>           shouldStop_{ false };
    std::thread                 thread_{};

    // Sends a PUT to keep the key alive.  Returns true on success.
    [[nodiscard]] bool keepAlive() noexcept;

    void keepAliveLoop() noexcept;
};

}  // namespace arbitrage::broker
