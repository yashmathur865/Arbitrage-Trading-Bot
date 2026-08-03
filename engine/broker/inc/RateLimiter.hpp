#pragma once

// RateLimiter.hpp — enforces Binance REST API rate limits before any order is sent.
//
// Binance enforces two independent limits:
//   • Order count / second:     max 10 per 1-second rolling window
//   • Order count / 10-seconds: max 100 per 10-second rolling window
//   • Order count / day:        max 200 per 24-hour rolling window
//
// All three must pass before an order is sent.  Additionally, if Binance
// returns HTTP 429 (rate-limit hit), a mandatory backoff period is enforced.
//
// The order I/O thread is the ONLY caller — no lock contention.
//
// Design: sliding window using a circular timestamp buffer (max 200 entries).
// For testability, the clock function is injected at construction.
//
// Implementation in RateLimiter.cpp.

#include <chrono>
#include <cstdint>
#include <functional>

namespace arbitrage::broker {

// ---------------------------------------------------------------------------
class RateLimiter
{
public:
    using TimePoint = std::chrono::steady_clock::time_point;
    using ClockFn   = std::function<TimePoint()>;

    // Default clock is steady_clock::now.
    // Tests inject a custom ClockFn to advance time without sleeping.
    explicit RateLimiter(ClockFn clockFn = std::chrono::steady_clock::now);

    // Returns true when all rate-limit windows allow an order to be sent.
    // Must be called from the order I/O thread only.
    [[nodiscard]] bool canSendOrder() noexcept;

    // Must be called immediately after an order is successfully sent.
    // Stamps the current time into the circular buffer.
    void recordOrderSent() noexcept;

    // Called when Binance returns HTTP 429.
    // Blocks all orders for retryAfterSeconds seconds.
    void onRateLimitHit(uint32_t retryAfterSeconds) noexcept;

    // Total number of times canSendOrder() returned false (throttle events).
    [[nodiscard]] uint64_t totalOrdersThrottled() const noexcept;

private:
    static constexpr uint32_t kMaxOrdersPerSecond    = 10u;
    static constexpr uint32_t kMaxOrdersPer10Seconds = 100u;
    static constexpr uint32_t kMaxOrdersPerDay       = 200u;

    // Circular buffer of timestamps for the last kMaxOrdersPerDay orders.
    TimePoint orderTimestamps_[kMaxOrdersPerDay]{};
    uint32_t  oldestTimestampIndex_{ 0u };
    uint32_t  totalOrdersInBuffer_{ 0u };

    // Mandatory backoff: no orders allowed until this point in time.
    TimePoint backoffUntil_{};

    uint64_t totalOrdersThrottled_{ 0u };

    ClockFn clockFn_;

    // Count orders in the timestamp buffer within the given duration.
    [[nodiscard]] uint32_t countOrdersInWindow(
        TimePoint               now,
        std::chrono::seconds    windowDuration) const noexcept;
};

}  // namespace arbitrage::broker
