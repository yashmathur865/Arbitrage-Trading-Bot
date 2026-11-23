#include "exchange/inc/ExchangeRulesGuard.hpp"

#include <algorithm>
#include <cstdio>

namespace arbitrage::exchange {

namespace {

[[nodiscard]] int64_t steadyNowMs() noexcept
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count() + 1;   // never 0
}

}  // namespace

// ---------------------------------------------------------------------------
// Free helpers
// ---------------------------------------------------------------------------

const char* tripReasonToString(TripReason reason) noexcept
{
    switch (reason)
    {
        case TripReason::None:              return "none";
        case TripReason::RulesChanged:      return "exchange rules changed";
        case TripReason::RulesInvalid:      return "exchange rules no longer tradable";
        case TripReason::RulesUnverifiable: return "exchange rules could not be verified";
        case TripReason::PrecisionLoss:     return "live data finer than precision scale";
        case TripReason::FilterRejections:  return "repeated exchange filter rejections";
        case TripReason::Manual:            return "manual trip";
    }
    return "unknown";
}

int exitCodeForTrip(TripReason reason) noexcept
{
    return (reason == TripReason::RulesUnverifiable) ? kExitRulesUnavailable : kExitRulesChanged;
}

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

ExchangeRulesGuard::ExchangeRulesGuard(RulesVenue orderVenue, RulesVenue dataVenue, RulesGuardConfig config)
    : config_{ config }
{
    order_.venue   = std::move(orderVenue);
    order_.enabled = static_cast<bool>(order_.venue.fetch);
    data_.venue    = std::move(dataVenue);
    data_.enabled  = static_cast<bool>(data_.venue.fetch);
}

ExchangeRulesGuard::~ExchangeRulesGuard()
{
    stopMonitor();
}

// ---------------------------------------------------------------------------
// fetchAndParse
// ---------------------------------------------------------------------------

RulesStatus ExchangeRulesGuard::fetchAndParse(
    const RulesVenue& venue, ExchangeRules& rules, std::string& detail, bool& reachable)
{
    std::string body = venue.fetch();

    reachable = !body.empty();
    if (!reachable)
    {
        detail = venue.name + ": no response";
        rules  = ExchangeRules{};
        return RulesStatus::Malformed;
    }

    const RulesStatus status = parseExchangeInfo(body, rules, detail);
    if (!detail.empty())
        detail = venue.name + ": " + detail;
    return status;
}

// ---------------------------------------------------------------------------
// initialize
// ---------------------------------------------------------------------------

StartupResult ExchangeRulesGuard::initialize(bool installProcessPrecision)
{
    if (!order_.enabled)
        return StartupResult::Unsupported;

    const auto fetchVenue = [&](VenueState& state, ExchangeRules& out, StartupResult& failure) -> bool {
        std::string detail;
        for (int attempt = 0; attempt < std::max(1, config_.startupAttempts); ++attempt)
        {
            bool              reachable = false;
            const RulesStatus status    = fetchAndParse(state.venue, out, detail, reachable);

            if (status == RulesStatus::Ok)
                return true;

            // Facts about the exchange that retrying will not change.
            if (reachable && (status == RulesStatus::SymbolMissing ||
                              status == RulesStatus::FilterMissing ||
                              status == RulesStatus::Unsupported))
            {
                std::fprintf(stderr, "[RulesGuard] startup: unsupported rules (%s): %s\n",
                             rulesStatusToString(status), detail.c_str());
                failure = StartupResult::Unsupported;
                return false;
            }

            std::fprintf(stderr, "[RulesGuard] startup: %s attempt %d/%d failed (%s): %s\n",
                         state.venue.name.c_str(), attempt + 1, config_.startupAttempts,
                         rulesStatusToString(status), detail.c_str());
            if (attempt + 1 < config_.startupAttempts && config_.startupRetryDelayMs > 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(config_.startupRetryDelayMs));
        }
        failure = StartupResult::Unavailable;
        return false;
    };

    StartupResult failure = StartupResult::Unavailable;

    ExchangeRules orderRules;
    if (!fetchVenue(order_, orderRules, failure))
        return failure;

    ExchangeRules dataRules;
    if (data_.enabled && !fetchVenue(data_, dataRules, failure))
        return failure;

    std::string detail;
    const RulesStatus derivedStatus =
        deriveRules(orderRules, data_.enabled ? &dataRules : nullptr, derived_, detail);
    if (derivedStatus != RulesStatus::Ok)
    {
        std::fprintf(stderr, "[RulesGuard] startup: cannot derive precision (%s): %s\n",
                     rulesStatusToString(derivedStatus), detail.c_str());
        return StartupResult::Unsupported;
    }

    if (installProcessPrecision && !installPrecision(derived_.table))
    {
        std::fprintf(stderr, "[RulesGuard] startup: a different precision table is already installed\n");
        return StartupResult::Unsupported;
    }

    order_.baseline = orderRules.fingerprint;
    orderBaseline_  = orderRules.fingerprint;
    data_.baseline  = dataRules.fingerprint;

    std::printf("[RulesGuard] verified: usdt=1e-%d ethBtcPrice=1e-%d ethLot=1e-%d btcLot=1e-%d "
                "fingerprint=%016llx\n",
                decimalPlacesOfFactor(derived_.table.usdt),
                decimalPlacesOfFactor(derived_.table.ethBtcPrice),
                decimalPlacesOfFactor(derived_.table.ethLot),
                decimalPlacesOfFactor(derived_.table.btcLot),
                static_cast<unsigned long long>(orderRules.fingerprint));

    markVerified();
    initialized_.store(true, std::memory_order_release);
    return StartupResult::Ready;
}

// ---------------------------------------------------------------------------
// Gate
// ---------------------------------------------------------------------------

void ExchangeRulesGuard::markVerified() noexcept
{
    lastVerifiedMs_.store(steadyNowMs(), std::memory_order_release);
    verificationCount_.fetch_add(1, std::memory_order_relaxed);
}

int64_t ExchangeRulesGuard::secondsSinceVerified() const noexcept
{
    const int64_t last = lastVerifiedMs_.load(std::memory_order_acquire);
    return last == 0 ? -1 : (steadyNowMs() - last) / 1000;
}

bool ExchangeRulesGuard::isTradingAllowed() const noexcept
{
    if (!initialized_.load(std::memory_order_acquire))
        return false;
    if (tripReason_.load(std::memory_order_acquire) != static_cast<uint8_t>(TripReason::None))
        return false;

    const int64_t last = lastVerifiedMs_.load(std::memory_order_acquire);
    return last != 0 && (steadyNowMs() - last) <= config_.maxUnverifiedMs;
}

bool ExchangeRulesGuard::isTripped() const noexcept
{
    return tripReason_.load(std::memory_order_acquire) != static_cast<uint8_t>(TripReason::None);
}

TripReason ExchangeRulesGuard::tripReason() const noexcept
{
    return static_cast<TripReason>(tripReason_.load(std::memory_order_acquire));
}

std::string ExchangeRulesGuard::tripDetail() const
{
    std::lock_guard<std::mutex> lock(detailMutex_);
    return tripDetail_;
}

void ExchangeRulesGuard::trip(TripReason reason, const std::string& detail) noexcept
{
    uint8_t expected = static_cast<uint8_t>(TripReason::None);
    if (!tripReason_.compare_exchange_strong(
            expected, static_cast<uint8_t>(reason), std::memory_order_acq_rel))
        return;   // already tripped: the first reason wins

    {
        {
            std::lock_guard<std::mutex> lock(detailMutex_);
            tripDetail_ = detail;
        }
        std::fprintf(stderr, "[RulesGuard] TRIPPED — %s: %s\n", tripReasonToString(reason), detail.c_str());
    }

    // Wake the monitor so it can stop promptly.
    {
        std::lock_guard<std::mutex> lock(monitorMutex_);
        wakeRequested_ = true;
    }
    monitorWake_.notify_all();
}

void ExchangeRulesGuard::evaluateStaleness() noexcept
{
    if (!initialized_.load(std::memory_order_acquire) || isTripped())
        return;

    const int64_t last = lastVerifiedMs_.load(std::memory_order_acquire);
    if (last != 0 && (steadyNowMs() - last) > config_.maxUnverifiedMs)
    {
        trip(TripReason::RulesUnverifiable,
             "no successful verification for " + std::to_string((steadyNowMs() - last) / 1000) + "s");
    }
}

// ---------------------------------------------------------------------------
// Signals
// ---------------------------------------------------------------------------

void ExchangeRulesGuard::reportPrecisionLoss(const char* where) noexcept
{
    precisionLossCount_.fetch_add(1, std::memory_order_relaxed);
    trip(TripReason::PrecisionLoss, std::string{ "non-zero digits beyond the precision scale in " } + where);
}

void ExchangeRulesGuard::reportFilterRejection() noexcept
{
    filterRejectionCount_.fetch_add(1, std::memory_order_relaxed);

    const int64_t now = steadyNowMs();
    bool          overLimit = false;
    {
        std::lock_guard<std::mutex> lock(rejectMutex_);
        recentRejectMs_.push_back(now);
        const int64_t cutoff = now - config_.filterRejectWindowMs;
        recentRejectMs_.erase(
            std::remove_if(recentRejectMs_.begin(), recentRejectMs_.end(),
                           [cutoff](int64_t stamp) { return stamp < cutoff; }),
            recentRejectMs_.end());
        overLimit = static_cast<int>(recentRejectMs_.size()) >= config_.filterRejectLimit;
    }

    if (overLimit)
        trip(TripReason::FilterRejections,
             std::to_string(config_.filterRejectLimit) + " filter rejections within " +
             std::to_string(config_.filterRejectWindowMs / 1000) + "s");

    // A rejection may mean the rules just changed: verify immediately.
    {
        std::lock_guard<std::mutex> lock(monitorMutex_);
        wakeRequested_ = true;
    }
    monitorWake_.notify_all();
}

uint64_t ExchangeRulesGuard::precisionLossCount() const noexcept
{
    return precisionLossCount_.load(std::memory_order_relaxed);
}

uint64_t ExchangeRulesGuard::filterRejectionCount() const noexcept
{
    return filterRejectionCount_.load(std::memory_order_relaxed);
}

uint64_t ExchangeRulesGuard::verificationCount() const noexcept
{
    return verificationCount_.load(std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// Verification
// ---------------------------------------------------------------------------

bool ExchangeRulesGuard::verifyVenue(VenueState& state)
{
    ExchangeRules rules;
    std::string   detail;
    bool          reachable = false;

    const RulesStatus status = fetchAndParse(state.venue, rules, detail, reachable);

    // An unreachable venue or an error body (rate limit, maintenance page) says
    // nothing about the rules: it is "not verified", never "changed".
    if (!reachable || status == RulesStatus::Malformed)
        return false;

    const bool changed = (rules.fingerprint != state.baseline) || (status != RulesStatus::Ok);
    if (!changed)
        return true;

    // A change must be seen twice, independently, before it halts trading: one
    // corrupted or partial response must not stop a healthy system.
    if (config_.confirmDelayMs > 0)
    {
        std::unique_lock<std::mutex> lock(monitorMutex_);
        monitorWake_.wait_for(lock, std::chrono::milliseconds(config_.confirmDelayMs),
                              [this] { return stopRequested_.load(); });
    }
    if (stopRequested_.load())
        return false;

    ExchangeRules confirm;
    std::string   confirmDetail;
    bool          confirmReachable = false;
    const RulesStatus confirmStatus = fetchAndParse(state.venue, confirm, confirmDetail, confirmReachable);

    if (!confirmReachable || confirmStatus == RulesStatus::Malformed)
        return false;   // cannot confirm: stays unverified, and the staleness clock keeps running

    const bool stillChanged = (confirm.fingerprint != state.baseline) || (confirmStatus != RulesStatus::Ok);
    if (!stillChanged)
    {
        std::fprintf(stderr, "[RulesGuard] %s: transient difference not confirmed — ignoring\n",
                     state.venue.name.c_str());
        return true;
    }

    char text[160];
    std::snprintf(text, sizeof(text), "%s fingerprint %016llx -> %016llx",
                  state.venue.name.c_str(),
                  static_cast<unsigned long long>(state.baseline),
                  static_cast<unsigned long long>(confirm.fingerprint));
    std::string message = text;
    if (!confirmDetail.empty())
        message += " (" + confirmDetail + ")";

    trip(confirmStatus == RulesStatus::Ok ? TripReason::RulesChanged : TripReason::RulesInvalid, message);
    return false;
}

bool ExchangeRulesGuard::checkNow()
{
    if (!initialized_.load(std::memory_order_acquire) || isTripped())
        return false;

    evaluateStaleness();
    if (isTripped())
        return false;

    bool allVerified = verifyVenue(order_);
    if (allVerified && data_.enabled)
        allVerified = verifyVenue(data_);

    if (allVerified && !isTripped())
        markVerified();
    return allVerified;
}

// ---------------------------------------------------------------------------
// Monitor thread
// ---------------------------------------------------------------------------

void ExchangeRulesGuard::startMonitor()
{
    if (monitorThread_.joinable())
        return;
    stopRequested_.store(false);
    monitorThread_ = std::thread([this]() noexcept { monitorLoop(); });
}

void ExchangeRulesGuard::stopMonitor() noexcept
{
    stopRequested_.store(true);
    {
        std::lock_guard<std::mutex> lock(monitorMutex_);
        wakeRequested_ = true;
    }
    monitorWake_.notify_all();
    if (monitorThread_.joinable())
        monitorThread_.join();
}

void ExchangeRulesGuard::monitorLoop() noexcept
{
    constexpr int kRetryAfterFailureMs = 10'000;
    int           waitMs               = config_.refreshIntervalMs;

    while (!stopRequested_.load() && !isTripped())
    {
        {
            std::unique_lock<std::mutex> lock(monitorMutex_);
            monitorWake_.wait_for(lock, std::chrono::milliseconds(waitMs),
                                  [this] { return wakeRequested_ || stopRequested_.load(); });
            wakeRequested_ = false;
        }
        if (stopRequested_.load() || isTripped())
            break;

        const bool verified = checkNow();
        // After a failed verification retry sooner than the normal interval.
        waitMs = verified ? config_.refreshIntervalMs
                          : std::min(config_.refreshIntervalMs, kRetryAfterFailureMs);
    }
}

}  // namespace arbitrage::exchange
