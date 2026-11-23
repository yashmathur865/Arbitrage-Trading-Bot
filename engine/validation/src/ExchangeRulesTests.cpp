#include <gtest/gtest.h>

#include "broker/inc/LegRiskStateMachine.hpp"
#include "broker/inc/OrderQuantityValidator.hpp"
#include "broker/inc/OrderWireFormat.hpp"
#include "book/inc/CrossRateSnapshot.hpp"
#include "config/inc/EngineJsonConfig.hpp"
#include "exchange/inc/ExchangeRules.hpp"
#include "exchange/inc/PrecisionTable.hpp"
#include "strategy/inc/CrossRateCalculator.hpp"
#include "strategy/inc/DepthAwareSizer.hpp"
#include "validation/inc/RulesTestSupport.hpp"

#include <functional>

using namespace arbitrage::exchange;
using namespace arbitrage::broker;
using namespace arbitrage::test;

// ===========================================================================
// Parsing the real exchange responses
// ===========================================================================

TEST(ExchangeRulesParse, RealMainnetCaptureParsesAndIsTradable)
{
    ExchangeRules rules;
    std::string   detail;
    ASSERT_EQ(parseExchangeInfo(readFixture("exchangeinfo_mainnet.json"), rules, detail), RulesStatus::Ok) << detail;

    for (const SymbolId symbol : { SymbolId::BtcUsdt, SymbolId::EthUsdt, SymbolId::EthBtc })
    {
        EXPECT_TRUE(rules.forSymbol(symbol).present);
        EXPECT_TRUE(rules.forSymbol(symbol).tradable);
    }
}

TEST(ExchangeRulesParse, ValuesAreTheRealOnesAndExactRegardlessOfPadding)
{
    ExchangeRules rules;
    std::string   detail;
    ASSERT_EQ(parseExchangeInfo(readFixture("exchangeinfo_mainnet.json"), rules, detail), RulesStatus::Ok) << detail;

    const SymbolRules& btc = rules.forSymbol(SymbolId::BtcUsdt);
    EXPECT_EQ(btc.tickSize.unscaled, 1);   EXPECT_EQ(btc.tickSize.decimals, 2);    // 0.01
    EXPECT_EQ(btc.lotStep.unscaled, 1);    EXPECT_EQ(btc.lotStep.decimals, 5);     // 0.00001
    EXPECT_EQ(btc.minNotional.unscaled, 5); EXPECT_EQ(btc.minNotional.decimals, 0);
    EXPECT_TRUE(btc.applyMinNotionalToMarket);
    EXPECT_FALSE(btc.applyMaxNotionalToMarket);

    const SymbolRules& eth = rules.forSymbol(SymbolId::EthUsdt);
    EXPECT_EQ(eth.lotStep.unscaled, 1);    EXPECT_EQ(eth.lotStep.decimals, 4);     // 0.0001

    // ETHBTC's real tick is 0.00001 (5 decimals); the engine's legacy constant said 6.
    const SymbolRules& ethBtc = rules.forSymbol(SymbolId::EthBtc);
    EXPECT_EQ(ethBtc.tickSize.unscaled, 1); EXPECT_EQ(ethBtc.tickSize.decimals, 5);
    EXPECT_EQ(ethBtc.minNotional.unscaled, 1); EXPECT_EQ(ethBtc.minNotional.decimals, 4);   // 0.0001 BTC

    // MARKET_LOT_SIZE has stepSize 0 (disabled) and a liquidity-dependent maxQty.
    EXPECT_TRUE(btc.hasMarketLot);
    EXPECT_EQ(btc.marketStep.unscaled, 0);
}

TEST(ExchangeRulesParse, SymbolOrderInTheResponseDoesNotMatter)
{
    // Mainnet lists ETHBTC first; testnet lists BTCUSDT first.  Rules are keyed by name.
    ExchangeRules mainnet, testnet;
    std::string   detail;
    ASSERT_EQ(parseExchangeInfo(readFixture("exchangeinfo_mainnet.json"), mainnet, detail), RulesStatus::Ok);
    ASSERT_EQ(parseExchangeInfo(readFixture("exchangeinfo_testnet.json"), testnet, detail), RulesStatus::Ok);

    for (const SymbolId symbol : { SymbolId::BtcUsdt, SymbolId::EthUsdt, SymbolId::EthBtc })
    {
        EXPECT_EQ(mainnet.forSymbol(symbol).lotStep.decimals, testnet.forSymbol(symbol).lotStep.decimals);
        EXPECT_EQ(mainnet.forSymbol(symbol).tickSize.decimals, testnet.forSymbol(symbol).tickSize.decimals);
    }
}

TEST(ExchangeRulesFingerprint, MainnetAndTestnetAgreeExceptForLiquidityDrivenMaxQty)
{
    ExchangeRules mainnet, testnet;
    std::string   detail;
    ASSERT_EQ(parseExchangeInfo(readFixture("exchangeinfo_mainnet.json"), mainnet, detail), RulesStatus::Ok);
    ASSERT_EQ(parseExchangeInfo(readFixture("exchangeinfo_testnet.json"), testnet, detail), RulesStatus::Ok);

    EXPECT_EQ(mainnet.fingerprint, testnet.fingerprint);
    EXPECT_NE(mainnet.forSymbol(SymbolId::BtcUsdt).marketMaxQty.unscaled,
              testnet.forSymbol(SymbolId::BtcUsdt).marketMaxQty.unscaled)
        << "the fixtures should differ in maxQty, or this test proves nothing";
}

TEST(ExchangeRulesFingerprint, StableAcrossFifteenHoursOfRealDrift)
{
    // The two captures were taken ~15 hours apart.  The only differences are
    // serverTime and MARKET_LOT_SIZE.maxQty; every precision/validity field matches.
    const std::string early = readFixture("exchangeinfo_mainnet.json");
    const std::string later = readFixture("exchangeinfo_mainnet_later.json");
    ASSERT_NE(early, later);

    ExchangeRules a, b;
    std::string   detail;
    ASSERT_EQ(parseExchangeInfo(early, a, detail), RulesStatus::Ok);
    ASSERT_EQ(parseExchangeInfo(later, b, detail), RulesStatus::Ok);
    EXPECT_EQ(a.fingerprint, b.fingerprint)
        << "real, harmless drift must not look like a rule change (it would restart the engine)";
}

// ===========================================================================
// Fingerprint sensitivity — every field that matters changes it; maxQty does not.
// ===========================================================================

namespace {

uint64_t fingerprintOf(const std::vector<SyntheticSymbol>& symbols)
{
    ExchangeRules rules;
    std::string   detail;
    // Variants that do not parse Ok still carry a fingerprint (it is what a
    // change is detected by), so the status is deliberately not asserted here.
    static_cast<void>(parseExchangeInfo(buildExchangeInfo(symbols), rules, detail));
    return rules.fingerprint;
}

}  // namespace

TEST(ExchangeRulesFingerprint, EveryRuleFieldThatMattersChangesIt)
{
    const uint64_t baseline = fingerprintOf(realisticSymbols());

    struct Mutation
    {
        const char*                                       name;
        std::function<void(std::vector<SyntheticSymbol>&)> apply;
    };
    const Mutation mutations[] = {
        { "tickSize",          [](auto& s) { s[0].tick = "0.10000000"; } },
        { "minPrice",          [](auto& s) { s[0].minPrice = "0.02000000"; } },
        { "maxPrice",          [](auto& s) { s[0].maxPrice = "999999.00000000"; } },
        { "lot minQty",        [](auto& s) { s[1].lotMin = "0.00020000"; } },
        { "lot maxQty",        [](auto& s) { s[1].lotMax = "8000.00000000"; } },
        { "lot stepSize",      [](auto& s) { s[0].step = "0.00010000"; } },
        { "market minQty",     [](auto& s) { s[2].marketMin = "0.00010000"; } },
        { "market stepSize",   [](auto& s) { s[2].marketStep = "0.00010000"; } },
        { "minNotional",       [](auto& s) { s[0].minNotional = "10.00000000"; } },
        { "maxNotional",       [](auto& s) { s[0].maxNotional = "1000.00000000"; } },
        { "applyMinToMarket",  [](auto& s) { s[0].applyMin = false; } },
        { "applyMaxToMarket",  [](auto& s) { s[0].applyMax = true; } },
        { "status",            [](auto& s) { s[1].status = "BREAK"; } },
        { "spot trading",      [](auto& s) { s[1].spotAllowed = false; } },
        { "MARKET order type", [](auto& s) { s[2].marketOrders = false; } },
        { "symbol removed",    [](auto& s) { s.pop_back(); } },
        { "notional removed",  [](auto& s) { s[0].notional = false; } },
    };

    for (const Mutation& mutation : mutations)
    {
        std::vector<SyntheticSymbol> symbols = realisticSymbols();
        mutation.apply(symbols);
        EXPECT_NE(fingerprintOf(symbols), baseline) << "fingerprint ignored a change to: " << mutation.name;
    }
}

TEST(ExchangeRulesFingerprint, MarketMaxQtyAloneDoesNotChangeIt)
{
    std::vector<SyntheticSymbol> symbols = realisticSymbols();
    const uint64_t baseline = fingerprintOf(symbols);
    symbols[0].marketMax = "777.12345678";
    symbols[1].marketMax = "1.00000000";
    EXPECT_EQ(fingerprintOf(symbols), baseline);
}

TEST(ExchangeRulesFingerprint, PaddingOfTheSameValueIsNotAChange)
{
    std::vector<SyntheticSymbol> symbols = realisticSymbols();
    const uint64_t baseline = fingerprintOf(symbols);
    symbols[0].step = "0.00001";   // same value, no padding
    symbols[0].tick = "0.01";
    EXPECT_EQ(fingerprintOf(symbols), baseline);
}

TEST(ExchangeRulesFingerprint, ExtraUnrelatedSymbolsAreIgnored)
{
    std::vector<SyntheticSymbol> symbols = realisticSymbols();
    const uint64_t baseline = fingerprintOf(symbols);

    SyntheticSymbol other;
    other.name = "SOLUSDT";
    symbols.push_back(other);
    EXPECT_EQ(fingerprintOf(symbols), baseline);
}

// ===========================================================================
// Failure modes — fail closed, with a distinct reason
// ===========================================================================

TEST(ExchangeRulesParse, NotTradableSymbolsAreReported)
{
    ExchangeRules rules;
    std::string   detail;

    auto symbols = realisticSymbols();
    symbols[1].status = "BREAK";
    EXPECT_EQ(parseExchangeInfo(buildExchangeInfo(symbols), rules, detail), RulesStatus::NotTradable);
    EXPECT_NE(detail.find("ETHUSDT"), std::string::npos) << detail;

    symbols = realisticSymbols();
    symbols[0].spotAllowed = false;
    EXPECT_EQ(parseExchangeInfo(buildExchangeInfo(symbols), rules, detail), RulesStatus::NotTradable);

    symbols = realisticSymbols();
    symbols[2].marketOrders = false;   // the engine only sends MARKET orders
    EXPECT_EQ(parseExchangeInfo(buildExchangeInfo(symbols), rules, detail), RulesStatus::NotTradable);
}

TEST(ExchangeRulesParse, MissingSymbolIsReportedButStillFingerprinted)
{
    auto symbols = realisticSymbols();
    const uint64_t full = fingerprintOf(symbols);
    symbols.pop_back();

    ExchangeRules rules;
    std::string   detail;
    EXPECT_EQ(parseExchangeInfo(buildExchangeInfo(symbols), rules, detail), RulesStatus::SymbolMissing);
    EXPECT_NE(rules.fingerprint, 0u);
    EXPECT_NE(rules.fingerprint, full) << "a vanished symbol must be detectable as a change";
}

TEST(ExchangeRulesParse, MissingRequiredFiltersAreReported)
{
    ExchangeRules rules;
    std::string   detail;

    const std::string base = buildExchangeInfo(realisticSymbols());
    // Rename the first PRICE_FILTER / LOT_SIZE so the symbol no longer carries one.
    EXPECT_EQ(parseExchangeInfo(replaceFirst(base, "\"filterType\":\"PRICE_FILTER\"", "\"filterType\":\"X_PRICE\""),
                                rules, detail), RulesStatus::FilterMissing);
    EXPECT_EQ(parseExchangeInfo(replaceFirst(base, "\"filterType\":\"LOT_SIZE\"", "\"filterType\":\"X_LOT\""),
                                rules, detail), RulesStatus::FilterMissing);
}

TEST(ExchangeRulesParse, ValuesFinerThanEightDecimalsAreRefused)
{
    auto symbols = realisticSymbols();
    symbols[0].tick = "0.000000001";
    ExchangeRules rules;
    std::string   detail;
    EXPECT_EQ(parseExchangeInfo(buildExchangeInfo(symbols), rules, detail), RulesStatus::FilterMissing);
}

TEST(ExchangeRulesParse, ErrorAndGarbageBodiesAreMalformedNeverRulesChanges)
{
    ExchangeRules rules;
    std::string   detail;
    for (const char* body : { "", "not json", "[]", "{}", "42",
                              R"({"code":-1003,"msg":"Too many requests; current limit is 6000 request weight per 1 MINUTE."})",
                              R"({"symbols":"nope"})" })
    {
        EXPECT_EQ(parseExchangeInfo(body, rules, detail), RulesStatus::Malformed) << body;
    }
}

TEST(ExchangeRulesParse, LegacyMinNotionalFilterIsStillRead)
{
    auto symbols = realisticSymbols();
    for (auto& symbol : symbols)
        symbol.legacyNotional = true;

    ExchangeRules rules;
    std::string   detail;
    ASSERT_EQ(parseExchangeInfo(buildExchangeInfo(symbols), rules, detail), RulesStatus::Ok) << detail;
    EXPECT_TRUE(rules.forSymbol(SymbolId::BtcUsdt).hasNotional);
    EXPECT_EQ(rules.forSymbol(SymbolId::BtcUsdt).minNotional.unscaled, 5);
    EXPECT_TRUE(rules.forSymbol(SymbolId::BtcUsdt).applyMinNotionalToMarket);
}

// ===========================================================================
// Deriving the precision table and order limits
// ===========================================================================

namespace {

DerivedRules deriveOk(const std::vector<SyntheticSymbol>& symbols,
                      const std::vector<SyntheticSymbol>* dataSymbols = nullptr)
{
    ExchangeRules orderRules, dataRules;
    std::string   detail;
    EXPECT_EQ(parseExchangeInfo(buildExchangeInfo(symbols), orderRules, detail), RulesStatus::Ok) << detail;
    if (dataSymbols != nullptr)
    {
        EXPECT_EQ(parseExchangeInfo(buildExchangeInfo(*dataSymbols), dataRules, detail), RulesStatus::Ok) << detail;
    }

    DerivedRules derived;
    EXPECT_EQ(deriveRules(orderRules, dataSymbols != nullptr ? &dataRules : nullptr, derived, detail),
              RulesStatus::Ok) << detail;
    return derived;
}

RulesStatus deriveStatus(const std::vector<SyntheticSymbol>& symbols, std::string& detail)
{
    ExchangeRules rules;
    EXPECT_EQ(parseExchangeInfo(buildExchangeInfo(symbols), rules, detail), RulesStatus::Ok) << detail;
    DerivedRules derived;
    return deriveRules(rules, nullptr, derived, detail);
}

}  // namespace

TEST(ExchangeRulesDerive, TodaysRealExchangeYieldsTheEnginesHistoricalScales)
{
    for (const char* fixture : { "exchangeinfo_mainnet.json", "exchangeinfo_testnet.json" })
    {
        ExchangeRules rules;
        std::string   detail;
        ASSERT_EQ(parseExchangeInfo(readFixture(fixture), rules, detail), RulesStatus::Ok) << detail;

        DerivedRules derived;
        ASSERT_EQ(deriveRules(rules, nullptr, derived, detail), RulesStatus::Ok) << detail;
        EXPECT_EQ(derived.table, kLegacyPrecision) << fixture;
    }
}

TEST(ExchangeRulesDerive, RealOrderLimits)
{
    ExchangeRules rules;
    std::string   detail;
    ASSERT_EQ(parseExchangeInfo(readFixture("exchangeinfo_mainnet.json"), rules, detail), RulesStatus::Ok);
    DerivedRules derived;
    ASSERT_EQ(deriveRules(rules, nullptr, derived, detail), RulesStatus::Ok) << detail;

    const OrderLimits& btc = derived.limitsFor(SymbolId::BtcUsdt);
    EXPECT_TRUE(btc.valid);
    EXPECT_EQ(btc.stepLots, 1);                    // 0.00001 at 1e5
    EXPECT_EQ(btc.minQuantityLots, 1);
    EXPECT_GT(btc.maxQuantityLots, 0);
    EXPECT_EQ(btc.minNotionalQuote, 500);          // 5 USDT at 1e2
    EXPECT_TRUE(btc.enforceMinNotional);
    EXPECT_FALSE(btc.enforceMaxNotional);

    const OrderLimits& ethBtc = derived.limitsFor(SymbolId::EthBtc);
    EXPECT_EQ(ethBtc.stepLots, 1);                 // 0.0001 at 1e4
    EXPECT_EQ(ethBtc.minNotionalQuote, 100);       // 0.0001 BTC at the ETHBTC price scale (1e6)
    EXPECT_TRUE(ethBtc.enforceMinNotional);
}

TEST(ExchangeRulesDerive, AFinerExchangeStepRaisesTheScaleSoNothingIsTruncated)
{
    auto symbols = realisticSymbols();
    symbols[0].step = "0.00000100";      // BTCUSDT step 1e-6
    symbols[0].lotMin = "0.00000100";
    symbols[1].tick = "0.00100000";      // ETHUSDT tick 1e-3 -> shared USDT scale
    symbols[1].minPrice = "0.00100000";

    const DerivedRules derived = deriveOk(symbols);
    EXPECT_EQ(derived.table.btcLot, 1'000'000);
    EXPECT_EQ(derived.table.usdt, 1'000);              // BTCUSDT and ETHUSDT share one USDT scale
    EXPECT_EQ(derived.limitsFor(SymbolId::BtcUsdt).stepLots, 1);
}

TEST(ExchangeRulesDerive, ACoarserExchangeStepKeepsTodaysUnitsAndEnforcesItAsAnIncrement)
{
    // The scale never shrinks below the legacy one; the coarser step is enforced as a
    // multiple, which is exactly "scaling to integers does not guarantee validity".
    auto symbols = realisticSymbols();
    symbols[1].step = "0.00100000";      // ETHUSDT step 1e-3 (legacy scale is 1e-4)
    symbols[1].lotMin = "0.00100000";

    const DerivedRules derived = deriveOk(symbols);
    EXPECT_EQ(derived.table.ethLot, 10'000);
    EXPECT_EQ(derived.limitsFor(SymbolId::EthUsdt).stepLots, 10);
    EXPECT_EQ(derived.limitsFor(SymbolId::EthUsdt).minQuantityLots, 10);
}

TEST(ExchangeRulesDerive, ANonPowerOfTenStepIsAnIntegerMultipleOfTheScale)
{
    auto symbols = realisticSymbols();
    symbols[1].step = "0.00050000";      // 5e-4: five lots at the 1e-4 scale
    symbols[1].lotMin = "0.00010000";    // minQty is not itself a multiple of the step

    const DerivedRules derived = deriveOk(symbols);
    const OrderLimits& eth = derived.limitsFor(SymbolId::EthUsdt);
    EXPECT_EQ(eth.stepLots, 5);
    EXPECT_EQ(eth.minQuantityLots, 5) << "the minimum is rounded up to a valid quantity";
}

TEST(ExchangeRulesDerive, MarketLotStepCombinesWithLotStepAsTheirLcm)
{
    auto symbols = realisticSymbols();
    symbols[0].step = "0.00100000";          // 100 lots at 1e5
    symbols[0].lotMin = "0.00100000";
    symbols[0].marketStep = "0.00150000";    // 150 lots

    const DerivedRules derived = deriveOk(symbols);
    EXPECT_EQ(derived.limitsFor(SymbolId::BtcUsdt).stepLots, 300);
}

TEST(ExchangeRulesDerive, BothVenuesAreCoveredSoNeitherVenuesQuotesAreTruncated)
{
    // Orders on one venue, quotes read from another: the scales cover both.
    auto orderSymbols = realisticSymbols();
    auto dataSymbols  = realisticSymbols();
    dataSymbols[2].tick = "0.00000010";      // ETHBTC tick 1e-7 on the data venue only

    const DerivedRules derived = deriveOk(orderSymbols, &dataSymbols);
    EXPECT_EQ(derived.table.ethBtcPrice, 10'000'000);
}

TEST(ExchangeRulesDerive, MaximumQuantityIsTheSmallerOfLotAndMarketMaximum)
{
    auto symbols = realisticSymbols();
    symbols[0].lotMax = "9000.00000000";
    symbols[0].marketMax = "12.50000000";
    EXPECT_EQ(deriveOk(symbols).limitsFor(SymbolId::BtcUsdt).maxQuantityLots, 1'250'000);

    symbols[0].marketMax = "0.00000000";     // disabled: ignore it
    EXPECT_EQ(deriveOk(symbols).limitsFor(SymbolId::BtcUsdt).maxQuantityLots, 900'000'000);
}

TEST(ExchangeRulesDerive, NotionalIsOnlyEnforcedWhereTheExchangeAppliesItToMarketOrders)
{
    auto symbols = realisticSymbols();
    symbols[0].applyMin = false;
    symbols[0].applyMax = true;
    symbols[0].maxNotional = "1000.00000000";

    const DerivedRules derived = deriveOk(symbols);
    const OrderLimits& btc     = derived.limitsFor(SymbolId::BtcUsdt);
    EXPECT_FALSE(btc.enforceMinNotional);
    EXPECT_TRUE(btc.enforceMaxNotional);
    EXPECT_EQ(btc.maxNotionalQuote, 100'000);    // 1000 USDT at 1e2
}

TEST(ExchangeRulesDerive, RulesTheEngineCannotRepresentAreRefusedNotApproximated)
{
    std::string detail;

    // Parses fine (10 integer digits, well under the ~9.2e10 limit of an 8-decimal int64), but
    // at ETHBTC's 1e6 price scale that is 9e15 ticks, past the 1e15 overflow-headroom limit for
    // the strategy and book arithmetic.  Refused at derivation, not approximated.
    auto symbols = realisticSymbols();
    symbols[2].maxPrice = "9000000000.00000000";
    EXPECT_EQ(deriveStatus(symbols, detail), RulesStatus::Unsupported) << detail;

    symbols = realisticSymbols();
    symbols[0].lotMin = "9001.00000000";                  // minimum above the maximum
    EXPECT_EQ(deriveStatus(symbols, detail), RulesStatus::Unsupported) << detail;
}

TEST(ExchangeRulesParse, ValuesTooLargeToRepresentAreRefusedAtParseTime)
{
    // 12 integer digits at 8 decimals overflows int64: refused, never wrapped.
    auto symbols = realisticSymbols();
    symbols[0].maxPrice = "999999999999.00000000";
    ExchangeRules rules;
    std::string   detail;
    EXPECT_EQ(parseExchangeInfo(buildExchangeInfo(symbols), rules, detail), RulesStatus::FilterMissing);
}

// ===========================================================================
// Order validation: the user's scenario — a step the scale does not guarantee
// ===========================================================================

namespace {

OrderRequest request(SymbolId symbol, int64_t lots)
{
    OrderRequest order;
    order.symbolId     = symbol;
    order.side         = OrderSide::Buy;
    order.quantityLots = lots;
    return order;
}

OrderLimits limitsFor(const std::vector<SyntheticSymbol>& symbols, SymbolId symbol)
{
    return deriveOk(symbols).limitsFor(symbol);
}

}  // namespace

TEST(OrderValidation, RoundsDownToTheExchangeStepInsteadOfSendingAnInvalidQuantity)
{
    // Binance moves ETHUSDT's stepSize from 0.0001 to 0.001.  The engine's lots are
    // still 1e-4, so 0.0123 ETH (123 lots) is representable but NOT a valid quantity.
    auto symbols = realisticSymbols();
    symbols[1].step = "0.00100000";
    symbols[1].lotMin = "0.00100000";

    const ValidationResult result =
        validateAndAdjustQuantity(request(SymbolId::EthUsdt, 123), limitsFor(symbols, SymbolId::EthUsdt), 0);
    ASSERT_TRUE(result.valid);
    EXPECT_EQ(result.adjustedQuantityLots, 120);    // 0.012 ETH: a multiple of 0.001
}

TEST(OrderValidation, DustBelowOneStepIsNotSent)
{
    auto symbols = realisticSymbols();
    symbols[1].step = "0.00100000";
    symbols[1].lotMin = "0.00100000";

    const ValidationResult result =
        validateAndAdjustQuantity(request(SymbolId::EthUsdt, 7), limitsFor(symbols, SymbolId::EthUsdt), 0);
    EXPECT_FALSE(result.valid);
    EXPECT_EQ(result.failure, ValidationFailure::BelowMinimumAfterStepRounding);
}

TEST(OrderValidation, ZeroNegativeAndUnavailableRulesAreRejectedWithDistinctReasons)
{
    const OrderLimits good = limitsFor(realisticSymbols(), SymbolId::EthUsdt);

    EXPECT_EQ(validateAndAdjustQuantity(request(SymbolId::EthUsdt, 0), good, 0).failure,
              ValidationFailure::ZeroOrNegativeQuantity);
    EXPECT_EQ(validateAndAdjustQuantity(request(SymbolId::EthUsdt, -5), good, 0).failure,
              ValidationFailure::ZeroOrNegativeQuantity);

    // There is no "skip validation when rules are missing" path any more.
    EXPECT_EQ(validateAndAdjustQuantity(request(SymbolId::EthUsdt, 1000), OrderLimits{}, 0).failure,
              ValidationFailure::RulesUnavailable);
}

TEST(OrderValidation, QuantityAboveTheMaximumIsRejectedNotClamped)
{
    auto symbols = realisticSymbols();
    symbols[0].marketMax = "1.00000000";
    const OrderLimits limits = limitsFor(symbols, SymbolId::BtcUsdt);    // max 100,000 lots

    EXPECT_TRUE(validateAndAdjustQuantity(request(SymbolId::BtcUsdt, 100'000), limits, 0).valid);
    EXPECT_EQ(validateAndAdjustQuantity(request(SymbolId::BtcUsdt, 100'001), limits, 0).failure,
              ValidationFailure::AboveMaximumQuantity);
}

TEST(OrderValidation, MinimumNotionalUsesASafetyMarginBecauseMarketOrdersUseTheAveragePrice)
{
    const OrderLimits btc = limitsFor(realisticSymbols(), SymbolId::BtcUsdt);   // min notional 5 USDT = 500 ticks
    const int64_t price = 6'000'000;                                            // $60,000

    // 8 lots = 0.00008 BTC = $4.80  -> below the minimum.
    EXPECT_EQ(validateAndAdjustQuantity(request(SymbolId::BtcUsdt, 8), btc, price).failure,
              ValidationFailure::BelowMinimumNotional);
    // 9 lots = $5.40: above 5.00 and above 5.05 (the 1% margin).
    EXPECT_TRUE(validateAndAdjustQuantity(request(SymbolId::BtcUsdt, 9), btc, price).valid);

    // Exactly the minimum is rejected: it could fall under it at the exchange's average price.
    // 5 USDT at $50,000 is 10 lots.
    EXPECT_EQ(validateAndAdjustQuantity(request(SymbolId::BtcUsdt, 10), btc, 5'000'000).failure,
              ValidationFailure::BelowMinimumNotional);
    EXPECT_TRUE(validateAndAdjustQuantity(request(SymbolId::BtcUsdt, 11), btc, 5'000'000).valid);
}

TEST(OrderValidation, NotionalIsSkippedOnlyWhenThereIsNoPriceEstimate)
{
    const OrderLimits btc = limitsFor(realisticSymbols(), SymbolId::BtcUsdt);
    EXPECT_TRUE(validateAndAdjustQuantity(request(SymbolId::BtcUsdt, 1), btc, 0).valid);
}

TEST(OrderValidation, EthBtcNotionalIsInBtcAtTheEthBtcPriceScale)
{
    const OrderLimits ethBtc = limitsFor(realisticSymbols(), SymbolId::EthBtc);   // min 0.0001 BTC = 100 ticks @1e6
    const int64_t price = 50'000;                                                  // 0.05 BTC per ETH

    // 1 lot = 0.0001 ETH = 0.000005 BTC -> far below 0.0001 BTC.
    EXPECT_EQ(validateAndAdjustQuantity(request(SymbolId::EthBtc, 1), ethBtc, price).failure,
              ValidationFailure::BelowMinimumNotional);
    // 100 lots = 0.01 ETH = 0.0005 BTC -> fine.
    EXPECT_TRUE(validateAndAdjustQuantity(request(SymbolId::EthBtc, 100), ethBtc, price).valid);
}

// ===========================================================================
// Wire format
// ===========================================================================

namespace {
std::string quantityText(SymbolId symbol, int64_t lots)
{
    char buffer[40];
    const int written = formatOrderQuantity(symbol, lots, buffer, sizeof(buffer));
    return written > 0 ? std::string{ buffer, static_cast<std::size_t>(written) } : "<fail>";
}
}  // namespace

TEST(OrderWireFormat, QuantitiesAreFormattedExactlyAtEachSymbolsLotScale)
{
    EXPECT_EQ(quantityText(SymbolId::BtcUsdt, 160),    "0.00160");
    EXPECT_EQ(quantityText(SymbolId::BtcUsdt, 1),      "0.00001");
    EXPECT_EQ(quantityText(SymbolId::EthUsdt, 1),      "0.0001");
    EXPECT_EQ(quantityText(SymbolId::EthBtc,  12'345), "1.2345");
    EXPECT_EQ(quantityText(SymbolId::EthUsdt, 0),      "0.0000");
    EXPECT_EQ(quantityText(SymbolId::Count,   5),      "<fail>");
}

TEST(OrderWireFormat, FormattingFollowsTheActiveScaleNotAFixedPrecision)
{
    test_support::ScopedPrecision fine{ PrecisionTable{ 1'000, 10'000'000, 100'000, 1'000'000 } };
    EXPECT_EQ(quantityText(SymbolId::EthUsdt, 12'345),    "0.12345");
    EXPECT_EQ(quantityText(SymbolId::BtcUsdt, 1),         "0.000001");
}

TEST(OrderWireFormat, FormattedQuantityIsAlwaysWholeLots_NoFloatingPointDrift)
{
    // The old code formatted via double: lots/1e5 printed with %.5f.  Every value must
    // survive a format -> parse round trip exactly.
    for (int64_t lots = 0; lots < 300'000; lots += 7)
    {
        char buffer[40];
        ASSERT_GT(formatOrderQuantity(SymbolId::BtcUsdt, lots, buffer, sizeof(buffer)), 0);
        const ScaledDecimal parsed = parseScaledDecimal(buffer, precision().btcLot);
        ASSERT_TRUE(parsed.ok());
        ASSERT_EQ(parsed.value, lots);
        ASSERT_FALSE(parsed.inexact);
    }
}

TEST(OrderWireFormat, FillAmountsUseTheRightScalePerAsset)
{
    OrderResult result{};
    applyFilledAmounts(SymbolId::EthUsdt, OrderSide::Buy, "0.50000000", "1500.00000000", result);
    EXPECT_EQ(result.executedQuantityLots, 5'000);            // 0.5 ETH at 1e4
    EXPECT_EQ(result.cumulativeQuoteQuantityTicks, 150'000);  // 1500 USDT at 1e2
    EXPECT_EQ(result.avgFillPriceTicks, 300'000);             // $3,000 at 1e2
    EXPECT_EQ(result.flags, 0);

    OrderResult btc{};
    applyFilledAmounts(SymbolId::BtcUsdt, OrderSide::Sell, "0.00160000", "96.00000000", btc);
    EXPECT_EQ(btc.executedQuantityLots, 160);                 // BTC lots at 1e5 — NOT the ETH scale
    EXPECT_EQ(btc.cumulativeQuoteQuantityTicks, 9'600);
}

TEST(OrderWireFormat, EthBtcQuoteAmountIsExactBtcNotTruncatedToZero)
{
    // The pre-existing bug: ETHBTC's quote amount is BTC, but it was parsed at the USDT
    // scale (x100), so 0.0016 BTC became 0 and leg 3 asked to sell 0 lots.
    OrderResult result{};
    applyFilledAmounts(SymbolId::EthBtc, OrderSide::Sell, "0.10000000", "0.00160123", result);
    EXPECT_EQ(result.cumulativeQuoteQuantityTicks, 160'123);  // exact 1e-8 BTC
    EXPECT_EQ(result.executedQuantityLots, 1'000);
}

TEST(OrderWireFormat, SpentQuoteRoundsUpAndReceivedQuoteRoundsDown)
{
    OrderResult spent{};
    applyFilledAmounts(SymbolId::EthUsdt, OrderSide::Buy, "0.01000000", "30.01234567", spent);
    EXPECT_EQ(spent.cumulativeQuoteQuantityTicks, 3'002);     // 30.01234567 -> 30.02 (never understate cost)

    OrderResult received{};
    applyFilledAmounts(SymbolId::EthUsdt, OrderSide::Sell, "0.01000000", "30.01234567", received);
    EXPECT_EQ(received.cumulativeQuoteQuantityTicks, 3'001);  // -> 30.01 (never overstate proceeds)
}

TEST(OrderWireFormat, AnExecutedQuantityFinerThanTheScaleIsFlagged)
{
    OrderResult result{};
    applyFilledAmounts(SymbolId::EthUsdt, OrderSide::Buy, "0.12345678", "370.00000000", result);
    EXPECT_NE(result.flags & kResultInexactQuantity, 0);
    EXPECT_EQ(result.executedQuantityLots, 1'234);            // rounded down, but flagged

    OrderResult garbage{};
    applyFilledAmounts(SymbolId::EthUsdt, OrderSide::Buy, "abc", "1.0", garbage);
    EXPECT_NE(garbage.flags & kResultInexactQuantity, 0) << "an unparseable executed quantity must not be trusted";
}

TEST(OrderWireFormat, ExchangeErrorsAreRecognisedAndFilterFailuresAreDistinct)
{
    int32_t code = 0;
    bool    filter = false;

    EXPECT_TRUE(parseExchangeError(R"({"code":-1013,"msg":"Filter failure: LOT_SIZE"})", code, filter));
    EXPECT_EQ(code, -1013);
    EXPECT_TRUE(filter);

    EXPECT_TRUE(parseExchangeError(R"({"code":-2010,"msg":"Account has insufficient balance for requested action."})", code, filter));
    EXPECT_EQ(code, -2010);
    EXPECT_FALSE(filter);

    // WebSocket API error envelope.
    EXPECT_TRUE(parseExchangeError(R"({"id":"1","status":400,"error":{"code":-1013,"msg":"Filter failure: NOTIONAL"}})", code, filter));
    EXPECT_EQ(code, -1013);
    EXPECT_TRUE(filter);

    // A successful order response carries no error code.
    EXPECT_FALSE(parseExchangeError(R"({"symbol":"BTCUSDT","orderId":28,"status":"FILLED","fills":[]})", code, filter));
    EXPECT_EQ(code, 0);
    EXPECT_FALSE(filter);
}

// ===========================================================================
// Strategy math is scale-correct: the same market gives the same economics
// at any precision.  (Defends against the hand-cancelled constants.)
// ===========================================================================

namespace {

struct ScaleMultipliers
{
    int64_t usdt;
    int64_t ethBtcPrice;
    int64_t ethLot;
    int64_t btcLot;
};

arbitrage::book::CrossRateSnapshot legacySnapshot()
{
    arbitrage::book::CrossRateSnapshot snap;
    snap.btcUsdtBestAskPriceTicks   = 6'000'000;   // $60,000
    snap.btcUsdtBestBidPriceTicks   = 5'999'900;
    snap.btcUsdtBestAskQuantityLots = 100'000;      // 1 BTC
    snap.btcUsdtBestBidQuantityLots = 100'000;
    snap.ethUsdtBestAskPriceTicks   = 300'000;      // $3,000
    snap.ethUsdtBestBidPriceTicks   = 299'900;
    snap.ethUsdtBestAskQuantityLots = 1'000'000;    // 100 ETH
    snap.ethUsdtBestBidQuantityLots = 1'000'000;
    snap.ethBtcBestAskPriceTicks    = 50'000;       // 0.05 BTC
    snap.ethBtcBestBidPriceTicks    = 49'900;
    snap.ethBtcBestAskQuantityLots  = 1'000'000;
    snap.ethBtcBestBidQuantityLots  = 1'000'000;
    snap.allSymbolsSynchronized     = true;
    return snap;
}

// The same market, expressed in a table whose scales are multiples of the legacy ones.
arbitrage::book::CrossRateSnapshot rescale(arbitrage::book::CrossRateSnapshot s, const ScaleMultipliers& m)
{
    s.btcUsdtBestAskPriceTicks   *= m.usdt;        s.btcUsdtBestBidPriceTicks   *= m.usdt;
    s.ethUsdtBestAskPriceTicks   *= m.usdt;        s.ethUsdtBestBidPriceTicks   *= m.usdt;
    s.ethBtcBestAskPriceTicks    *= m.ethBtcPrice; s.ethBtcBestBidPriceTicks    *= m.ethBtcPrice;
    s.btcUsdtBestAskQuantityLots *= m.btcLot;      s.btcUsdtBestBidQuantityLots *= m.btcLot;
    s.ethUsdtBestAskQuantityLots *= m.ethLot;      s.ethUsdtBestBidQuantityLots *= m.ethLot;
    s.ethBtcBestAskQuantityLots  *= m.ethLot;      s.ethBtcBestBidQuantityLots  *= m.ethLot;
    return s;
}

PrecisionTable tableFor(const ScaleMultipliers& m)
{
    return PrecisionTable{ 100 * m.usdt, 1'000'000 * m.ethBtcPrice, 10'000 * m.ethLot, 100'000 * m.btcLot };
}

}  // namespace

TEST(ScaleInvariance, CrossRateRatiosAreIdenticalAtEveryScale)
{
    using arbitrage::strategy::CrossRateCalculator;
    const auto legacy = legacySnapshot();
    const int64_t ratioA = CrossRateCalculator::computeDirectionARatio(legacy);
    const int64_t ratioB = CrossRateCalculator::computeDirectionBRatio(legacy);
    ASSERT_GT(ratioA, 0);
    ASSERT_GT(ratioB, 0);

    for (const ScaleMultipliers m : { ScaleMultipliers{ 10, 1, 1, 1 }, ScaleMultipliers{ 1, 100, 1, 1 },
                                      ScaleMultipliers{ 1, 1, 10, 10 }, ScaleMultipliers{ 10, 100, 10, 10 },
                                      ScaleMultipliers{ 1'000, 100, 10'000, 1'000 } })
    {
        test_support::ScopedPrecision scope{ tableFor(m) };
        const auto scaled = rescale(legacy, m);
        EXPECT_EQ(CrossRateCalculator::computeDirectionARatio(scaled), ratioA)
            << "usdt x" << m.usdt << " ethBtcPrice x" << m.ethBtcPrice;
        EXPECT_EQ(CrossRateCalculator::computeDirectionBRatio(scaled), ratioB)
            << "usdt x" << m.usdt << " ethBtcPrice x" << m.ethBtcPrice;
    }
}

TEST(ScaleInvariance, CapacityScalesWithUsdtAndNeverLosesValue)
{
    using arbitrage::strategy::DepthAwareSizer;
    using arbitrage::strategy::TradeDirection;

    // Thin books so the depth capacity (not the $100 cap) is what binds:
    // 123 ETH lots = 0.0123 ETH at $3,000.07 = about $36.90, well under the cap.
    auto legacy = legacySnapshot();
    legacy.ethUsdtBestAskQuantityLots = 123;
    legacy.ethUsdtBestAskPriceTicks   = 300'007;

    const int64_t legacyCapacity = DepthAwareSizer::computeMaxNotionalUsdtTicks(legacy, TradeDirection::AToB);
    ASSERT_GT(legacyCapacity, 0);
    ASSERT_LT(legacyCapacity, DepthAwareSizer::maximumNotionalUsdtTicks());

    for (const ScaleMultipliers m : { ScaleMultipliers{ 10, 1, 1, 1 }, ScaleMultipliers{ 10, 100, 10, 10 },
                                      ScaleMultipliers{ 1'000, 100, 10'000, 1'000 } })
    {
        test_support::ScopedPrecision scope{ tableFor(m) };
        const int64_t capacity =
            DepthAwareSizer::computeMaxNotionalUsdtTicks(rescale(legacy, m), TradeDirection::AToB);
        // Same notional in USDT, now at m.usdt times the resolution: within one legacy tick.
        EXPECT_GE(capacity, legacyCapacity * m.usdt);
        EXPECT_LT(capacity, (legacyCapacity + 1) * m.usdt);
    }
}

TEST(ScaleInvariance, TheNotionalCapIsOneHundredUsdtAtAnyScale)
{
    using arbitrage::strategy::DepthAwareSizer;
    EXPECT_EQ(DepthAwareSizer::maximumNotionalUsdtTicks(), 10'000);
    test_support::ScopedPrecision scope{ PrecisionTable{ 100'000, 1'000'000, 10'000, 100'000 } };
    EXPECT_EQ(DepthAwareSizer::maximumNotionalUsdtTicks(), 10'000'000);
}

TEST(ScaleInvariance, LegOneQuantityIsTheSameTradeAtEveryScale)
{
    using namespace arbitrage::strategy;
    using arbitrage::broker::LegRiskStateMachine;

    const auto legacy = legacySnapshot();
    TriangularOpportunity opportunity;
    opportunity.netProfitBasisPoints     = 20;
    opportunity.maximumNotionalUsdtTicks = 10'000;   // $100

    for (const TradeDirection direction : { TradeDirection::AToB, TradeDirection::BToA })
    {
        opportunity.direction = direction;
        LegRiskStateMachine legacyMachine;
        ASSERT_TRUE(legacyMachine.attempt(opportunity, legacy));
        const int64_t legacyLots = legacyMachine.currentOrderRequest().quantityLots;
        ASSERT_GT(legacyLots, 0);

        const ScaleMultipliers m{ 10, 100, 10, 10 };
        test_support::ScopedPrecision scope{ tableFor(m) };
        TriangularOpportunity scaledOpportunity = opportunity;
        scaledOpportunity.maximumNotionalUsdtTicks *= m.usdt;

        LegRiskStateMachine scaledMachine;
        ASSERT_TRUE(scaledMachine.attempt(scaledOpportunity, rescale(legacy, m)));
        const int64_t scaledLots = scaledMachine.currentOrderRequest().quantityLots;
        EXPECT_GE(scaledLots, legacyLots * m.ethLot);
        EXPECT_LT(scaledLots, (legacyLots + 1) * m.ethLot);
    }
}

TEST(ScaleInvariance, RiskLimitsKeepTheirMeaningWhenTheScaleGetsFiner)
{
    arbitrage::config::EngineJsonConfig config;
    config.maximumEthInventoryLots = 10'000;    // legacy lots: 1 ETH
    config.maximumBtcInventoryLots = 100'000;   // legacy lots: 1 BTC
    config.maximumDrawdownUsdt     = 100.0;

    const auto legacyLimits = config.toRiskLimits();
    EXPECT_EQ(legacyLimits.maximumEthInventoryLots, 10'000);
    EXPECT_EQ(legacyLimits.maximumBtcInventoryLots, 100'000);
    EXPECT_EQ(legacyLimits.maximumDrawdownUsdtTicks, 10'000);

    test_support::ScopedPrecision scope{ PrecisionTable{ 1'000, 1'000'000, 100'000, 1'000'000 } };
    const auto fineLimits = config.toRiskLimits();
    EXPECT_EQ(fineLimits.maximumEthInventoryLots, 100'000);      // still 1 ETH
    EXPECT_EQ(fineLimits.maximumBtcInventoryLots, 1'000'000);    // still 1 BTC
    EXPECT_EQ(fineLimits.maximumDrawdownUsdtTicks, 100'000);     // still $100
}
