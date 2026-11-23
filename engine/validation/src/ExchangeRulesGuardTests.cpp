#include <gtest/gtest.h>

#include "broker/inc/LiveBroker.hpp"
#include "core/inc/GuardedShutdown.hpp"
#include "exchange/inc/ExchangeRulesGuard.hpp"
#include "validation/inc/RulesTestSupport.hpp"

#include <chrono>
#include <functional>
#include <set>
#include <thread>

using namespace arbitrage::exchange;
using namespace arbitrage::test;
using namespace std::chrono_literals;

namespace {

bool waitUntil(const std::function<bool()>& condition, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (condition())
            return true;
        std::this_thread::sleep_for(5ms);
    }
    return condition();
}

// The real mainnet body with BTCUSDT's lot step changed (0.00001 -> 0.00010): a genuine
// rule change.  Built from the synthetic builder so the mutation is unambiguous.
std::string changedRules()
{
    auto symbols = realisticSymbols();
    symbols[0].step = "0.00010000";
    symbols[0].lotMin = "0.00010000";
    return buildExchangeInfo(symbols);
}

std::string haltedSymbol()
{
    auto symbols = realisticSymbols();
    symbols[1].status = "BREAK";
    return buildExchangeInfo(symbols);
}

constexpr const char* kRateLimitBody =
    R"({"code":-1003,"msg":"Too many requests; current limit is 6000 request weight per 1 MINUTE."})";

}  // namespace

// ===========================================================================
// Startup
// ===========================================================================

TEST(RulesGuardStartup, VerifiesTheRealExchangeAndOpensTheGate)
{
    VerifiedGuard verified;
    EXPECT_TRUE(verified.guard->isTradingAllowed());
    EXPECT_FALSE(verified.guard->isTripped());
    EXPECT_EQ(verified.guard->rules().table, kLegacyPrecision);
    EXPECT_NE(verified.guard->baselineFingerprint(), 0u);
    EXPECT_GE(verified.guard->verificationCount(), 1u);
}

TEST(RulesGuardStartup, TheGateIsClosedUntilInitializeSucceeds)
{
    FakeVenue venue{ readFixture("exchangeinfo_mainnet.json") };
    ExchangeRulesGuard guard{ venue.venue(), RulesVenue{}, fastGuardConfig() };
    EXPECT_FALSE(guard.isTradingAllowed()) << "a guard that never verified anything must not allow trading";
    EXPECT_FALSE(guard.checkNow());
}

TEST(RulesGuardStartup, UnreachableExchangeIsUnavailableAfterRetries)
{
    FakeVenue venue{ "" };
    venue.setReachable(false);
    ExchangeRulesGuard guard{ venue.venue(), RulesVenue{}, fastGuardConfig() };

    EXPECT_EQ(guard.initialize(false), StartupResult::Unavailable);
    EXPECT_EQ(venue.calls(), fastGuardConfig().startupAttempts);
    EXPECT_FALSE(guard.isTradingAllowed());
}

TEST(RulesGuardStartup, RateLimitedResponseIsRetriedAndIsNotTreatedAsRules)
{
    FakeVenue venue{ kRateLimitBody };
    ExchangeRulesGuard guard{ venue.venue(), RulesVenue{}, fastGuardConfig() };
    EXPECT_EQ(guard.initialize(false), StartupResult::Unavailable);
    EXPECT_FALSE(guard.isTradingAllowed());
}

TEST(RulesGuardStartup, TransientFailuresAreRetriedThenSucceed)
{
    FakeVenue venue{ readFixture("exchangeinfo_mainnet.json") };
    venue.enqueue("");                      // network blip
    venue.enqueue(kRateLimitBody);          // then a 429 body
    ExchangeRulesGuard guard{ venue.venue(), RulesVenue{}, fastGuardConfig() };

    EXPECT_EQ(guard.initialize(false), StartupResult::Ready);
    EXPECT_EQ(venue.calls(), 3);
    EXPECT_TRUE(guard.isTradingAllowed());
}

TEST(RulesGuardStartup, RulesTheEngineCannotUseAreUnsupportedWithoutRetrying)
{
    // Retrying cannot fix a missing symbol or filter, and a blind restart loop would hide it.
    auto symbols = realisticSymbols();
    symbols.pop_back();
    FakeVenue venue{ buildExchangeInfo(symbols) };
    ExchangeRulesGuard guard{ venue.venue(), RulesVenue{}, fastGuardConfig() };

    EXPECT_EQ(guard.initialize(false), StartupResult::Unsupported);
    EXPECT_EQ(venue.calls(), 1);
    EXPECT_FALSE(guard.isTradingAllowed());
}

TEST(RulesGuardStartup, UnrepresentableRulesAreUnsupported)
{
    auto symbols = realisticSymbols();
    symbols[2].maxPrice = "99999999999.00000000";
    FakeVenue venue{ buildExchangeInfo(symbols) };
    ExchangeRulesGuard guard{ venue.venue(), RulesVenue{}, fastGuardConfig() };
    EXPECT_EQ(guard.initialize(false), StartupResult::Unsupported);
}

TEST(RulesGuardStartup, AHaltedSymbolIsUnavailableSoTheSupervisorRetriesLater)
{
    FakeVenue venue{ haltedSymbol() };
    ExchangeRulesGuard guard{ venue.venue(), RulesVenue{}, fastGuardConfig() };
    EXPECT_EQ(guard.initialize(false), StartupResult::Unavailable);
}

TEST(RulesGuardStartup, WithoutAnOrderVenueItCannotRun)
{
    ExchangeRulesGuard guard{ RulesVenue{}, RulesVenue{}, fastGuardConfig() };
    EXPECT_EQ(guard.initialize(false), StartupResult::Unsupported);
}

// ===========================================================================
// Change detection
// ===========================================================================

TEST(RulesGuardChange, UnchangedRulesStayVerified)
{
    VerifiedGuard verified;
    const uint64_t before = verified.guard->verificationCount();
    EXPECT_TRUE(verified.guard->checkNow());
    EXPECT_TRUE(verified.guard->isTradingAllowed());
    EXPECT_GT(verified.guard->verificationCount(), before);
}

TEST(RulesGuardChange, RealFifteenHourDriftDoesNotTrip)
{
    // Switch from the early capture to the one taken ~15 hours later.  The only
    // differences are serverTime and MARKET_LOT_SIZE.maxQty.
    VerifiedGuard verified;
    verified.venue.setBody(readFixture("exchangeinfo_mainnet_later.json"));

    EXPECT_TRUE(verified.guard->checkNow());
    EXPECT_FALSE(verified.guard->isTripped());
}

TEST(RulesGuardChange, ARealRuleChangeTripsTheGateAndSelectsRestart)
{
    VerifiedGuard verified;
    verified.venue.setBody(changedRules());

    EXPECT_FALSE(verified.guard->checkNow());
    EXPECT_TRUE(verified.guard->isTripped());
    EXPECT_FALSE(verified.guard->isTradingAllowed());
    EXPECT_EQ(verified.guard->tripReason(), TripReason::RulesChanged);
    EXPECT_EQ(exitCodeForTrip(verified.guard->tripReason()), kExitRulesChanged);
    EXPECT_NE(verified.guard->tripDetail().find("fingerprint"), std::string::npos) << verified.guard->tripDetail();
}

TEST(RulesGuardChange, ASingleCorruptedResponseDoesNotHaltTrading)
{
    // The change must be seen twice.  One bad body, then the real one again: ignore.
    VerifiedGuard verified;
    verified.venue.enqueue(changedRules());

    EXPECT_TRUE(verified.guard->checkNow());
    EXPECT_FALSE(verified.guard->isTripped());
    EXPECT_TRUE(verified.guard->isTradingAllowed());
}

TEST(RulesGuardChange, AChangeThatCannotBeConfirmedIsNotTrippedButIsNotVerified)
{
    VerifiedGuard verified;
    verified.venue.enqueue(changedRules());   // first fetch sees the change...
    // ...then the confirming fetch is rate limited.
    verified.venue.enqueue(kRateLimitBody);

    EXPECT_FALSE(verified.guard->checkNow());
    EXPECT_FALSE(verified.guard->isTripped());
    EXPECT_TRUE(verified.guard->isTradingAllowed()) << "still within the unverified allowance";
}

TEST(RulesGuardChange, ErrorBodiesAndOutagesAreNotRuleChanges)
{
    VerifiedGuard verified;

    verified.venue.setBody(kRateLimitBody);
    EXPECT_FALSE(verified.guard->checkNow());
    EXPECT_FALSE(verified.guard->isTripped());

    verified.venue.setReachable(false);
    EXPECT_FALSE(verified.guard->checkNow());
    EXPECT_FALSE(verified.guard->isTripped());
}

TEST(RulesGuardChange, AHaltedSymbolTripsAsNoLongerTradable)
{
    VerifiedGuard verified;
    verified.venue.setBody(haltedSymbol());

    EXPECT_FALSE(verified.guard->checkNow());
    EXPECT_EQ(verified.guard->tripReason(), TripReason::RulesInvalid);
    EXPECT_EQ(exitCodeForTrip(TripReason::RulesInvalid), kExitRulesChanged);
}

TEST(RulesGuardChange, ARemovedSymbolTrips)
{
    VerifiedGuard verified;
    auto symbols = realisticSymbols();
    symbols.pop_back();
    verified.venue.setBody(buildExchangeInfo(symbols));

    EXPECT_FALSE(verified.guard->checkNow());
    EXPECT_TRUE(verified.guard->isTripped());
}

TEST(RulesGuardChange, ATripIsFinalEvenIfTheRulesComeBack)
{
    VerifiedGuard verified;
    verified.venue.setBody(changedRules());
    ASSERT_FALSE(verified.guard->checkNow());
    ASSERT_TRUE(verified.guard->isTripped());

    verified.venue.setBody(readFixture("exchangeinfo_mainnet.json"));   // restored
    EXPECT_FALSE(verified.guard->checkNow());
    EXPECT_FALSE(verified.guard->isTradingAllowed()) << "recovery is a restart, never an in-place reopen";

    verified.guard->trip(TripReason::Manual, "later reason");
    EXPECT_EQ(verified.guard->tripReason(), TripReason::RulesChanged) << "the first reason wins";
}

TEST(RulesGuardChange, ADataVenueChangeTripsEvenWhenTheOrderVenueIsUnchanged)
{
    FakeVenue orderVenue{ readFixture("exchangeinfo_testnet.json") };
    FakeVenue dataVenue{ readFixture("exchangeinfo_mainnet.json") };
    ExchangeRulesGuard guard{ orderVenue.venue("testnet"), dataVenue.venue("mainnet"), fastGuardConfig() };
    ASSERT_EQ(guard.initialize(false), StartupResult::Ready);
    ASSERT_TRUE(guard.checkNow());

    dataVenue.setBody(changedRules());
    EXPECT_FALSE(guard.checkNow());
    EXPECT_EQ(guard.tripReason(), TripReason::RulesChanged);
    EXPECT_NE(guard.tripDetail().find("mainnet"), std::string::npos) << guard.tripDetail();
}

// ===========================================================================
// Staleness: the gate must not depend on a healthy monitor thread
// ===========================================================================

TEST(RulesGuardStaleness, RulesThatCannotBeVerifiedForTooLongCloseTheGate)
{
    RulesGuardConfig config = fastGuardConfig();
    config.maxUnverifiedMs  = 60;
    FakeVenue venue{ readFixture("exchangeinfo_mainnet.json") };
    ExchangeRulesGuard guard{ venue.venue(), RulesVenue{}, config };
    ASSERT_EQ(guard.initialize(false), StartupResult::Ready);
    ASSERT_TRUE(guard.isTradingAllowed());

    venue.setReachable(false);
    std::this_thread::sleep_for(150ms);

    // No monitor thread is running at all, and nobody called evaluateStaleness():
    // the gate is still closed, because staleness is evaluated on every read.
    EXPECT_FALSE(guard.isTradingAllowed());

    guard.evaluateStaleness();
    EXPECT_TRUE(guard.isTripped());
    EXPECT_EQ(guard.tripReason(), TripReason::RulesUnverifiable);
    EXPECT_EQ(exitCodeForTrip(TripReason::RulesUnverifiable), kExitRulesUnavailable);
}

TEST(RulesGuardStaleness, ASuccessfulVerificationResetsTheClock)
{
    RulesGuardConfig config = fastGuardConfig();
    config.maxUnverifiedMs  = 200;
    FakeVenue venue{ readFixture("exchangeinfo_mainnet.json") };
    ExchangeRulesGuard guard{ venue.venue(), RulesVenue{}, config };
    ASSERT_EQ(guard.initialize(false), StartupResult::Ready);

    for (int round = 0; round < 6; ++round)
    {
        std::this_thread::sleep_for(60ms);
        ASSERT_TRUE(guard.checkNow());
        ASSERT_TRUE(guard.isTradingAllowed()) << "round " << round;
    }
}

// ===========================================================================
// Signals from the engine
// ===========================================================================

TEST(RulesGuardSignals, PrecisionLossTripsImmediately)
{
    VerifiedGuard verified;
    verified.guard->reportPrecisionLoss("depth stream");

    EXPECT_TRUE(verified.guard->isTripped());
    EXPECT_EQ(verified.guard->tripReason(), TripReason::PrecisionLoss);
    EXPECT_EQ(verified.guard->precisionLossCount(), 1u);
    EXPECT_NE(verified.guard->tripDetail().find("depth stream"), std::string::npos);
    EXPECT_EQ(exitCodeForTrip(TripReason::PrecisionLoss), kExitRulesChanged);
}

TEST(RulesGuardSignals, FilterRejectionsTripOnlyAfterTheLimitWithinTheWindow)
{
    VerifiedGuard verified;
    verified.guard->reportFilterRejection();
    verified.guard->reportFilterRejection();
    EXPECT_FALSE(verified.guard->isTripped());
    EXPECT_EQ(verified.guard->filterRejectionCount(), 2u);

    verified.guard->reportFilterRejection();
    EXPECT_TRUE(verified.guard->isTripped());
    EXPECT_EQ(verified.guard->tripReason(), TripReason::FilterRejections);
}

TEST(RulesGuardSignals, RejectionsSpreadBeyondTheWindowDoNotAccumulate)
{
    RulesGuardConfig config = fastGuardConfig();
    config.filterRejectWindowMs = 40;
    FakeVenue venue{ readFixture("exchangeinfo_mainnet.json") };
    ExchangeRulesGuard guard{ venue.venue(), RulesVenue{}, config };
    ASSERT_EQ(guard.initialize(false), StartupResult::Ready);

    for (int index = 0; index < 5; ++index)
    {
        guard.reportFilterRejection();
        std::this_thread::sleep_for(70ms);
    }
    EXPECT_FALSE(guard.isTripped());
}

TEST(RulesGuardSignals, ExitCodesAndNamesAreDefinedForEveryReason)
{
    std::set<std::string> names;
    for (const TripReason reason : { TripReason::None, TripReason::RulesChanged, TripReason::RulesInvalid,
                                     TripReason::RulesUnverifiable, TripReason::PrecisionLoss,
                                     TripReason::FilterRejections, TripReason::Manual })
    {
        const std::string name = tripReasonToString(reason);
        EXPECT_FALSE(name.empty());
        names.insert(name);
        const int code = exitCodeForTrip(reason);
        EXPECT_TRUE(code == kExitRulesChanged || code == kExitRulesUnavailable);
    }
    EXPECT_EQ(names.size(), 7u) << "every reason needs a distinct, readable name";
    EXPECT_EQ(kExitRulesChanged, 75);
    EXPECT_EQ(kExitRulesUnavailable, 76);
    EXPECT_EQ(kExitRulesUnsupported, 78);
}

// ===========================================================================
// The monitor thread, end to end
// ===========================================================================

TEST(RulesGuardMonitor, NoticesARuleChangeOnItsOwn)
{
    VerifiedGuard verified;
    verified.guard->startMonitor();
    verified.venue.setBody(changedRules());

    EXPECT_TRUE(waitUntil([&] { return verified.guard->isTripped(); }, 3s));
    EXPECT_EQ(verified.guard->tripReason(), TripReason::RulesChanged);
}

TEST(RulesGuardMonitor, ARejectedOrderTriggersAnImmediateVerificationNotAFullInterval)
{
    // Refresh interval is a minute; a single filter rejection must still surface the
    // change within moments, because it wakes the monitor.
    RulesGuardConfig config = fastGuardConfig();
    config.refreshIntervalMs = 60'000;
    FakeVenue venue{ readFixture("exchangeinfo_mainnet.json") };
    ExchangeRulesGuard guard{ venue.venue(), RulesVenue{}, config };
    ASSERT_EQ(guard.initialize(false), StartupResult::Ready);
    guard.startMonitor();

    venue.setBody(changedRules());
    guard.reportFilterRejection();   // one rejection: below the limit on its own

    EXPECT_TRUE(waitUntil([&] { return guard.isTripped(); }, 3s));
    EXPECT_EQ(guard.tripReason(), TripReason::RulesChanged) << "found by re-verifying, not by counting rejects";
}

TEST(RulesGuardMonitor, HealthyRulesKeepVerifyingWithoutTripping)
{
    VerifiedGuard verified;
    verified.guard->startMonitor();
    std::this_thread::sleep_for(250ms);

    EXPECT_FALSE(verified.guard->isTripped());
    EXPECT_GT(verified.guard->verificationCount(), 3u);
    EXPECT_TRUE(verified.guard->isTradingAllowed());
}

TEST(RulesGuardMonitor, StoppingIsPromptEvenWithALongInterval)
{
    RulesGuardConfig config = fastGuardConfig();
    config.refreshIntervalMs = 60'000;
    FakeVenue venue{ readFixture("exchangeinfo_mainnet.json") };
    ExchangeRulesGuard guard{ venue.venue(), RulesVenue{}, config };
    ASSERT_EQ(guard.initialize(false), StartupResult::Ready);
    guard.startMonitor();

    const auto start = std::chrono::steady_clock::now();
    guard.stopMonitor();
    EXPECT_LT(std::chrono::steady_clock::now() - start, 1s);
}

TEST(RulesGuardMonitor, KeepsRetryingAfterAnOutageAndRecovers)
{
    VerifiedGuard verified;
    verified.guard->startMonitor();

    verified.venue.setReachable(false);
    std::this_thread::sleep_for(80ms);
    EXPECT_FALSE(verified.guard->isTripped());

    verified.venue.setReachable(true);
    const uint64_t before = verified.guard->verificationCount();
    EXPECT_TRUE(waitUntil([&] { return verified.guard->verificationCount() > before; }, 3s));
    EXPECT_FALSE(verified.guard->isTripped());
}

// ===========================================================================
// LiveBroker: the gate stops NEW attempts, and the broker fails closed
// ===========================================================================

namespace {

arbitrage::strategy::TriangularOpportunity profitable()
{
    arbitrage::strategy::TriangularOpportunity opportunity;
    opportunity.direction                = arbitrage::strategy::TradeDirection::AToB;
    opportunity.netProfitBasisPoints     = 20;
    opportunity.maximumNotionalUsdtTicks = 10'000;
    return opportunity;
}

arbitrage::book::CrossRateSnapshot snapshot()
{
    arbitrage::book::CrossRateSnapshot snap;
    snap.btcUsdtBestBidPriceTicks = 5'999'900;  snap.btcUsdtBestAskPriceTicks = 6'000'000;
    snap.ethUsdtBestBidPriceTicks = 299'900;    snap.ethUsdtBestAskPriceTicks = 300'000;
    snap.ethBtcBestBidPriceTicks  = 49'900;     snap.ethBtcBestAskPriceTicks  = 50'000;
    snap.allSymbolsSynchronized   = true;
    return snap;
}

}  // namespace

TEST(RulesGuardBroker, WithoutAGuardNoTradeIsAcceptedAndStartRefusesToRun)
{
    const arbitrage::broker::BinanceAuthenticator auth{ "/tmp/rg_test_nonexistent.json" };
    arbitrage::broker::KillSwitch::RiskLimits limits;
    arbitrage::broker::LiveBroker broker{ auth, limits, true };

    EXPECT_FALSE(broker.attemptTrade(profitable(), snapshot()));
    EXPECT_EQ(broker.totalTradesAttempted(), 0u);

    broker.start(0);   // fails closed before touching the network
    EXPECT_TRUE(broker.killSwitch().isTriggered());
}

TEST(RulesGuardBroker, ATrippedGuardRefusesNewAttemptsButTheQueueIsObservable)
{
    const arbitrage::broker::BinanceAuthenticator auth{ "/tmp/rg_test_nonexistent.json" };
    arbitrage::broker::KillSwitch::RiskLimits limits;
    limits.maximumTradesPerMinute = 0u;
    arbitrage::broker::LiveBroker broker{ auth, limits, true };

    VerifiedGuard verified;
    broker.setRulesGuard(verified.guard.get());

    EXPECT_TRUE(broker.isQuiescent());
    ASSERT_TRUE(broker.attemptTrade(profitable(), snapshot()));
    EXPECT_FALSE(broker.isQuiescent()) << "a queued attempt means the broker is not drained";
    EXPECT_EQ(broker.totalTradesAttempted(), 1u);

    verified.guard->trip(TripReason::RulesChanged, "test");
    EXPECT_FALSE(broker.attemptTrade(profitable(), snapshot()));
    EXPECT_EQ(broker.totalTradesAttempted(), 1u) << "no new attempt after the trip";
}

TEST(RulesGuardBroker, TheKillSwitchIsNotUsedForRuleChangesSoInFlightTradesCanFinish)
{
    // The rules gate and the kill switch are deliberately separate: the kill switch aborts
    // mid-attempt (stranding a position), the rules gate only stops new attempts.
    const arbitrage::broker::BinanceAuthenticator auth{ "/tmp/rg_test_nonexistent.json" };
    arbitrage::broker::KillSwitch::RiskLimits limits;
    arbitrage::broker::LiveBroker broker{ auth, limits, true };

    VerifiedGuard verified;
    broker.setRulesGuard(verified.guard.get());
    verified.guard->trip(TripReason::RulesChanged, "test");

    EXPECT_FALSE(broker.killSwitch().isTriggered());
    EXPECT_TRUE(broker.killSwitch().isTradingAllowed());
}

// ===========================================================================
// Guarded shutdown: draining and the event file the supervisor reads
// ===========================================================================

#include <cstdio>
#include <fstream>
#include <sstream>

using arbitrage::core::RulesEvent;
using arbitrage::core::rulesEventToJson;
using arbitrage::core::waitForQuiescence;
using arbitrage::core::writeRulesEvent;

TEST(GuardedShutdown, ReturnsOnceQuiescenceHoldsForTheRequiredPolls)
{
    int polls = 0;
    const bool drained = waitForQuiescence([&] { ++polls; return true; }, 1s, 1ms, 3);
    EXPECT_TRUE(drained);
    EXPECT_EQ(polls, 3);
}

TEST(GuardedShutdown, TimesOutWhenWorkNeverFinishes)
{
    const auto start   = std::chrono::steady_clock::now();
    const bool drained = waitForQuiescence([] { return false; }, 60ms, 5ms, 3);
    EXPECT_FALSE(drained);
    EXPECT_GE(std::chrono::steady_clock::now() - start, 60ms);
}

TEST(GuardedShutdown, AFlickerOfQuietDoesNotCountAsDrained)
{
    // The queue can look empty for an instant between an attempt being popped and being
    // counted as started.  One quiet poll must not be enough.
    const bool pattern[] = { false, true, true, false, true, true, true, true };
    std::size_t index = 0;
    int         polls = 0;

    const bool drained = waitForQuiescence(
        [&] { ++polls; return pattern[std::min(index++, std::size(pattern) - 1)]; }, 1s, 1ms, 3);

    EXPECT_TRUE(drained);
    EXPECT_EQ(polls, 7) << "must wait for three CONSECUTIVE quiet polls after the flicker";
}

TEST(GuardedShutdown, EventJsonCarriesTheFieldsTheSupervisorNeeds)
{
    RulesEvent event;
    event.reason      = TripReason::RulesChanged;
    event.detail      = "order fingerprint 76e759a8dd8091d7 -> 5402ed407889d24f";
    event.exitCode    = kExitRulesChanged;
    event.fingerprint = 0x76e759a8dd8091d7ULL;
    event.drained     = true;
    event.timestampMs = 1'794'000'000'000;

    const std::string json = rulesEventToJson(event);
    EXPECT_NE(json.find("\"exit_code\": 75"), std::string::npos) << json;
    EXPECT_NE(json.find("\"reason\": \"exchange rules changed\""), std::string::npos) << json;
    EXPECT_NE(json.find("\"baseline_fingerprint\": \"76e759a8dd8091d7\""), std::string::npos) << json;
    EXPECT_NE(json.find("\"drained\": true"), std::string::npos) << json;
    EXPECT_NE(json.find("\"timestamp_ms\": 1794000000000"), std::string::npos) << json;
}

TEST(GuardedShutdown, EventJsonEscapesQuotesAndControlCharacters)
{
    RulesEvent event;
    event.reason = TripReason::RulesInvalid;
    event.detail = "bad \"quote\" and\nnewline\tand \\ slash";
    const std::string json = rulesEventToJson(event);
    EXPECT_NE(json.find("bad \\\"quote\\\" and\\nnewline\\tand \\\\ slash"), std::string::npos) << json;

    // The whole detail value must sit on a single physical line.
    const std::size_t detailStart = json.find("\"detail\"");
    const std::size_t lineEnd     = json.find('\n', detailStart);
    ASSERT_NE(detailStart, std::string::npos);
    ASSERT_NE(lineEnd, std::string::npos);
    EXPECT_NE(json.substr(detailStart, lineEnd - detailStart).find("slash\","), std::string::npos) << json;
}

TEST(GuardedShutdown, EventFileIsWrittenAtomicallyAndReadableBack)
{
    const std::string path = "/tmp/rules_event_test.json";
    std::remove(path.c_str());

    RulesEvent event;
    event.reason   = TripReason::PrecisionLoss;
    event.detail   = "depth stream";
    event.exitCode = kExitRulesChanged;
    ASSERT_TRUE(writeRulesEvent(path, event));

    std::ifstream file{ path };
    std::stringstream contents;
    contents << file.rdbuf();
    EXPECT_NE(contents.str().find("\"reason\": \"live data finer than precision scale\""), std::string::npos);

    std::ifstream leftover{ path + ".tmp" };
    EXPECT_FALSE(leftover.good()) << "the temporary file must not be left behind";
    std::remove(path.c_str());
}

TEST(GuardedShutdown, ARewriteReplacesThePreviousEventWholesale)
{
    const std::string path = "/tmp/rules_event_test2.json";
    RulesEvent first;
    first.reason = TripReason::RulesChanged;
    first.detail = std::string(500, 'x');            // long first event
    ASSERT_TRUE(writeRulesEvent(path, first));

    RulesEvent second;
    second.reason = TripReason::Manual;
    second.detail = "short";
    ASSERT_TRUE(writeRulesEvent(path, second));

    std::ifstream file{ path };
    std::stringstream contents;
    contents << file.rdbuf();
    EXPECT_EQ(contents.str().find(std::string(20, 'x')), std::string::npos)
        << "no remnant of the longer previous file";
    EXPECT_NE(contents.str().find("short"), std::string::npos);
    std::remove(path.c_str());
}

TEST(GuardedShutdown, WritingToAnImpossiblePathReportsFailure)
{
    RulesEvent event;
    EXPECT_FALSE(writeRulesEvent("/nonexistent_dir_for_test/event.json", event));
}
