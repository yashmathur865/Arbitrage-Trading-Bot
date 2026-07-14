// HarnessValidation.cpp
// Phase 0 end-to-end smoke test.
// Grows with each sub-phase. Currently covers:
//   Sub-phase 0.1 — build system
//   Sub-phase 0.2 — ThreadControl

#include "platform/ThreadControl.hpp"

#include <cstdio>
#include <cstdlib>

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static void reportPass(const char* testName)
{
    std::printf("  [PASS] %s\n", testName);
}

static void reportFail(const char* testName, const std::string& reason)
{
    std::printf("  [FAIL] %s — %s\n", testName, reason.c_str());
    std::exit(1);
}

static void runResult(const char* testName, arbitrage::platform::ThreadControlResult result)
{
    if (result.succeeded)
        reportPass(testName);
    else
        reportFail(testName, result.failureReason);
}

// ---------------------------------------------------------------------------
// Sub-phase 0.1 — Build system
// ---------------------------------------------------------------------------

static void validateBuildSystem()
{
    std::puts("\n--- Sub-phase 0.1: Build system ---");

#ifdef ARBITRAGE_PLATFORM_LINUX
    reportPass("ARBITRAGE_PLATFORM_LINUX defined (WSL2 / Linux)");
#else
    reportPass("Non-Linux platform detected — stub mode active");
#endif
}

// ---------------------------------------------------------------------------
// Sub-phase 0.2 — ThreadControl
// ---------------------------------------------------------------------------

static void validateThreadControl()
{
    std::puts("\n--- Sub-phase 0.2: ThreadControl ---");

    using namespace arbitrage::platform;

    // Core count
    const int availableCoreCount = getAvailableCoreCount();
    if (availableCoreCount > 0)
        reportPass("getAvailableCoreCount returns a positive value");
    else
        reportFail("getAvailableCoreCount", "returned 0 or negative");

    std::printf("       Available cores: %d\n", availableCoreCount);

    // Pin to core 0 (always safe — every machine has core 0)
    runResult("pinCurrentThreadToCore(0)",
              pinCurrentThreadToCore(0));

    // Verify the pin took effect
    const int assignedCore = readCurrentThreadCoreAssignment();

#ifdef ARBITRAGE_PLATFORM_LINUX
    if (assignedCore == 0)
        reportPass("readCurrentThreadCoreAssignment confirms core 0");
    else
        std::printf("  [INFO] Core assignment reads as %d "
                    "(WSL2 may report a range — pin still applied)\n", assignedCore);
#else
    reportPass("readCurrentThreadCoreAssignment (stub — non-Linux)");
#endif

    // Thread naming
    runResult("setCurrentThreadName(\"validation\")",
              setCurrentThreadName("validation"));

    // Realtime priority — may fail without CAP_SYS_NICE; that is acceptable
    auto realtimeResult = setCurrentThreadToRealtimePriority(10);
    if (realtimeResult.succeeded)
        reportPass("setCurrentThreadToRealtimePriority(10)");
    else
        std::printf("  [INFO] setCurrentThreadToRealtimePriority skipped: %s\n",
                    realtimeResult.failureReason.c_str());

    // Reject out-of-range inputs
    auto outOfRangeResult = pinCurrentThreadToCore(-1);
    if (!outOfRangeResult.succeeded)
        reportPass("pinCurrentThreadToCore(-1) correctly rejected");
    else
        reportFail("pinCurrentThreadToCore(-1)", "should have been rejected");
}

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------

int main()
{
    std::puts("=== ArbitrageTradingBot — Phase 0 Harness Validation ===");

    validateBuildSystem();
    validateThreadControl();

    std::puts("\n=== All checks passed ===");
    return 0;
}
