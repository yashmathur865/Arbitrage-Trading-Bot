// HarnessValidation.cpp
// Phase 0 end-to-end smoke test.
// This file grows with each sub-phase — currently a bare stub that proves the
// build system is correctly configured.

#include <cstdio>

int main()
{
    std::puts("ArbitrageTradingBot — Phase 0 harness validation");
    std::puts("Build system: OK");

#ifdef ARBITRAGE_PLATFORM_LINUX
    std::puts("Platform:     Linux (full hot-path features available)");
#else
    std::puts("Platform:     Non-Linux (stub mode — hot-path features disabled)");
#endif

    return 0;
}
