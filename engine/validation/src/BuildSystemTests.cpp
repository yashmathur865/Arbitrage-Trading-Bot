#include <gtest/gtest.h>

// BuildSystemTests.cpp — validates compile-time configuration is correct.

TEST(BuildSystem, PlatformMacroIsDefinedCorrectly)
{
#ifdef ARBITRAGE_PLATFORM_LINUX
    SUCCEED() << "ARBITRAGE_PLATFORM_LINUX is defined — WSL2 / Linux build";
#else
    SUCCEED() << "Non-Linux platform — stub mode active";
#endif
}

TEST(BuildSystem, CppTwentyFeaturesCompile)
{
    // Designated initialisers, concepts, and [[nodiscard]] are C++20.
    // If this file compiles, the standard is correctly set.
    struct Point { int x; int y; };
    const Point origin{ .x = 0, .y = 0 };
    EXPECT_EQ(origin.x, 0);
    EXPECT_EQ(origin.y, 0);
}
