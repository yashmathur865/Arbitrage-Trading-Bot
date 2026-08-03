#include "broker/inc/RateLimiter.hpp"

namespace arbitrage::broker {

RateLimiter::RateLimiter(ClockFn clockFn)
    : clockFn_{ std::move(clockFn) }
{
    // Pre-fill the timestamp buffer with the epoch so they're all "very old"
    // and never accidentally counted as recent orders.
    for (TimePoint& ts : orderTimestamps_)
        ts = TimePoint{};
}

// ---------------------------------------------------------------------------
// countOrdersInWindow
// ---------------------------------------------------------------------------

uint32_t RateLimiter::countOrdersInWindow(
    TimePoint            now,
    std::chrono::seconds windowDuration) const noexcept
{
    const TimePoint windowStart = now - windowDuration;
    uint32_t orderCount = 0u;
    for (const TimePoint& ts : orderTimestamps_)
    {
        // Skip sentinel (epoch = TimePoint{}) slots that were never recorded.
        // Without this guard, on systems up < 24 h the day window has a
        // negative start, making all epoch-initialised entries appear "recent".
        if (ts != TimePoint{} && ts > windowStart)
            ++orderCount;
    }
    return orderCount;
}

// ---------------------------------------------------------------------------
// canSendOrder
// ---------------------------------------------------------------------------

bool RateLimiter::canSendOrder() noexcept
{
    const TimePoint now = clockFn_();

    // Mandatory backoff from a previous 429 response.
    if (now < backoffUntil_)
    {
        ++totalOrdersThrottled_;
        return false;
    }

    // Check all three windows.
    if (countOrdersInWindow(now, std::chrono::seconds{ 1 })  >= kMaxOrdersPerSecond ||
        countOrdersInWindow(now, std::chrono::seconds{ 10 }) >= kMaxOrdersPer10Seconds ||
        countOrdersInWindow(now, std::chrono::seconds{ 86400 }) >= kMaxOrdersPerDay)
    {
        ++totalOrdersThrottled_;
        return false;
    }

    return true;
}

// ---------------------------------------------------------------------------
// recordOrderSent
// ---------------------------------------------------------------------------

void RateLimiter::recordOrderSent() noexcept
{
    // Insert the current timestamp into the circular buffer.
    orderTimestamps_[oldestTimestampIndex_] = clockFn_();
    oldestTimestampIndex_ = (oldestTimestampIndex_ + 1u) % kMaxOrdersPerDay;
    if (totalOrdersInBuffer_ < kMaxOrdersPerDay)
        ++totalOrdersInBuffer_;
}

// ---------------------------------------------------------------------------
// onRateLimitHit
// ---------------------------------------------------------------------------

void RateLimiter::onRateLimitHit(uint32_t retryAfterSeconds) noexcept
{
    backoffUntil_ = clockFn_() + std::chrono::seconds{ retryAfterSeconds };
}

// ---------------------------------------------------------------------------
// totalOrdersThrottled
// ---------------------------------------------------------------------------

uint64_t RateLimiter::totalOrdersThrottled() const noexcept
{
    return totalOrdersThrottled_;
}

}  // namespace arbitrage::broker
