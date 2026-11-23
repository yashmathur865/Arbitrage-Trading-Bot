#pragma once

// ExchangeRulesGuard.hpp — keeps the engine honest about the exchange's rules.
//
// Startup:  fetch the rules, prove the engine can represent them, install the
//           precision table (once, before any thread starts).  Refuse to start if
//           that cannot be done.
// Runtime:  a monitor thread re-fetches the rules; ANY change to a field that
//           affects parsing or order validity trips the guard.  Trading stops for
//           NEW attempts immediately; the owner then drains in-flight work, shuts
//           down and exits so the supervisor restarts the process, which re-fetches
//           and re-derives everything from scratch.  Nothing is hot-swapped.
//
// A tripped guard never un-trips: recovery is a restart.
//
// Thread-safety: isTradingAllowed()/isTripped()/trip()/report*() are safe from any
// thread.  rules() is written by initialize() before threads start and is read-only
// afterwards.

#include "exchange/inc/ExchangeRules.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace arbitrage::exchange {

// Process exit codes the supervisor (python watchdog) understands.
inline constexpr int kExitRulesChanged      = 75;   // restart now: refetch fresh rules
inline constexpr int kExitRulesUnavailable  = 76;   // could not verify rules: retry later
inline constexpr int kExitRulesUnsupported  = 78;   // rules cannot be represented: do NOT blind-restart

enum class TripReason : uint8_t
{
    None,
    RulesChanged,        // a fingerprinted field differs from the verified baseline
    RulesInvalid,        // the exchange now reports something we cannot trade (symbol halted, ...)
    RulesUnverifiable,   // could not re-verify the rules for too long
    PrecisionLoss,       // live quotes/fills are finer than the active precision scale
    FilterRejections,    // the exchange keeps rejecting orders on filters our validator accepted
    Manual,
};

[[nodiscard]] const char* tripReasonToString(TripReason reason) noexcept;

// Exit code the process should return for a given trip.
[[nodiscard]] int exitCodeForTrip(TripReason reason) noexcept;

struct RulesGuardConfig
{
    int refreshIntervalMs{ 60'000 };      // how often rules are re-verified
    int maxUnverifiedMs{ 300'000 };       // gate closes if rules cannot be verified this long
    int confirmDelayMs{ 1'500 };          // wait before the confirming second fetch
    int filterRejectLimit{ 3 };           // rejects in the window before tripping on rejections alone
    int filterRejectWindowMs{ 600'000 };
    int startupAttempts{ 5 };
    int startupRetryDelayMs{ 2'000 };
};

// One place the rules come from.  `fetch` returns the response body, or an empty
// string when the venue could not be reached.
struct RulesVenue
{
    std::string                  name;
    std::function<std::string()> fetch;
};

enum class StartupResult : uint8_t
{
    Ready,
    Unavailable,   // could not fetch / parse after retries (network, rate limit, bad body)
    Unsupported,   // fetched fine, but the engine cannot represent or trade these rules
};

class ExchangeRulesGuard
{
public:
    // `orderVenue` is where orders are placed.  `dataVenue` (optional) is where quotes
    // are read from, when different (e.g. orders on testnet, market data from mainnet).
    ExchangeRulesGuard(RulesVenue orderVenue, RulesVenue dataVenue, RulesGuardConfig config = {});
    ~ExchangeRulesGuard();

    ExchangeRulesGuard(const ExchangeRulesGuard&)            = delete;
    ExchangeRulesGuard& operator=(const ExchangeRulesGuard&) = delete;

    // Fetch, parse and derive the rules, then (by default) install the process
    // precision table.  Call once, before any thread that reads precision() starts.
    // Tests pass installProcessPrecision=false: the table can only be installed once
    // per process.
    [[nodiscard]] StartupResult initialize(bool installProcessPrecision = true);

    // Starts / stops the periodic re-verification thread.
    void startMonitor();
    void stopMonitor() noexcept;

    // One verification pass.  Exposed so tests and the monitor share one code path.
    // Returns true when every venue matched its verified baseline.
    bool checkNow();

    // -----------------------------------------------------------------------
    // Gate
    // -----------------------------------------------------------------------

    // True only when initialized, not tripped, and the rules were verified recently
    // enough.  The age test is evaluated here, on the caller's thread, so a hung
    // monitor cannot leave the gate open.
    [[nodiscard]] bool isTradingAllowed() const noexcept;
    [[nodiscard]] bool isTripped() const noexcept;
    [[nodiscard]] TripReason tripReason() const noexcept;
    [[nodiscard]] std::string tripDetail() const;

    // Closes the gate for good.  The first reason wins.
    void trip(TripReason reason, const std::string& detail) noexcept;

    // Evaluates the unverified-too-long condition and trips if it holds.  Cheap;
    // the owner's main loop calls it so the trip is recorded even with no traffic.
    void evaluateStaleness() noexcept;

    // -----------------------------------------------------------------------
    // Signals from other threads
    // -----------------------------------------------------------------------

    // A depth frame or fill carried digits finer than the active scale.
    void reportPrecisionLoss(const char* where) noexcept;

    // The exchange rejected an order on a trading-rule filter.  Wakes the monitor for
    // an immediate re-verification; repeated rejections trip the guard on their own.
    void reportFilterRejection() noexcept;

    // -----------------------------------------------------------------------
    // Verified state (valid after a successful initialize())
    // -----------------------------------------------------------------------
    [[nodiscard]] const DerivedRules& rules() const noexcept { return derived_; }
    [[nodiscard]] uint64_t baselineFingerprint() const noexcept { return orderBaseline_; }
    [[nodiscard]] int64_t secondsSinceVerified() const noexcept;
    [[nodiscard]] uint64_t precisionLossCount() const noexcept;
    [[nodiscard]] uint64_t filterRejectionCount() const noexcept;
    [[nodiscard]] uint64_t verificationCount() const noexcept;

private:
    struct VenueState
    {
        RulesVenue venue;
        uint64_t   baseline{ 0 };
        bool       enabled{ false };
    };

    // Fetches and parses one venue.  `body` stays empty on a network failure.
    [[nodiscard]] RulesStatus fetchAndParse(const RulesVenue& venue, ExchangeRules& rules,
                                            std::string& detail, bool& reachable);

    // Compares a venue against its baseline; returns true if it is unchanged.
    // Trips the guard (after a confirming fetch) when it differs.
    [[nodiscard]] bool verifyVenue(VenueState& state);

    void monitorLoop() noexcept;
    void markVerified() noexcept;

    VenueState       order_;
    VenueState       data_;
    uint64_t         orderBaseline_{ 0 };
    RulesGuardConfig config_;
    DerivedRules     derived_{};

    std::atomic<bool>       initialized_{ false };
    std::atomic<uint8_t>    tripReason_{ static_cast<uint8_t>(TripReason::None) };
    mutable std::mutex      detailMutex_;
    std::string             tripDetail_;

    std::atomic<int64_t>    lastVerifiedMs_{ 0 };     // steady-clock ms; 0 = never
    std::atomic<uint64_t>   precisionLossCount_{ 0 };
    std::atomic<uint64_t>   filterRejectionCount_{ 0 };
    std::atomic<uint64_t>   verificationCount_{ 0 };

    // Timestamps (steady ms) of recent filter rejections, guarded by rejectMutex_.
    std::mutex              rejectMutex_;
    std::vector<int64_t>    recentRejectMs_;

    std::mutex              monitorMutex_;
    std::condition_variable monitorWake_;
    bool                    wakeRequested_{ false };
    std::atomic<bool>       stopRequested_{ false };
    std::thread             monitorThread_;
};

}  // namespace arbitrage::exchange
