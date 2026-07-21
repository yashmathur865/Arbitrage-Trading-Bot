#include <gtest/gtest.h>

#include "harness/inc/LogRecord.hpp"

#include <cstring>

// LogRecordTests.cpp — validates fixed-size binary record construction,
// severity mapping, message copying, overflow safety, and size constraints.

using arbitrage::harness::LogRecord;
using arbitrage::harness::LogSeverity;

// ---------------------------------------------------------------------------

TEST(LogRecord, SizeFitsWithinFourCacheLines)
{
    // The static_assert in LogRecord.hpp enforces this at compile time.
    // This runtime test documents the requirement explicitly.
    EXPECT_LE(sizeof(LogRecord), 256u)
        << "LogRecord must fit within 4 × 64 = 256 bytes";
}

TEST(LogRecord, BuildSetsAllSeverityLevelsCorrectly)
{
    EXPECT_EQ(LogRecord::build(LogSeverity::Debug,   "x").severity, LogSeverity::Debug);
    EXPECT_EQ(LogRecord::build(LogSeverity::Info,    "x").severity, LogSeverity::Info);
    EXPECT_EQ(LogRecord::build(LogSeverity::Warning, "x").severity, LogSeverity::Warning);
    EXPECT_EQ(LogRecord::build(LogSeverity::Error,   "x").severity, LogSeverity::Error);
    EXPECT_EQ(LogRecord::build(LogSeverity::Fatal,   "x").severity, LogSeverity::Fatal);
}

TEST(LogRecord, BuildCopiesMessageVerbatim)
{
    constexpr std::string_view kMessage = "order_book_synchronised";
    const LogRecord record = LogRecord::build(LogSeverity::Info, kMessage);

    EXPECT_STREQ(record.message, "order_book_synchronised");
}

TEST(LogRecord, LongMessageIsTruncatedAndNullTerminated)
{
    // Build a message longer than kMaximumMessageLength.
    const std::string oversizedMessage(512u, 'A');
    const LogRecord record = LogRecord::build(LogSeverity::Info, oversizedMessage);

    // The stored message must be null-terminated and within the buffer.
    const std::size_t storedLength = std::strlen(record.message);
    EXPECT_LT(storedLength, LogRecord::kMaximumMessageLength)
        << "long message must be truncated, not allowed to overflow the buffer";

    // Every stored character must be 'A' — no corruption beyond truncation.
    for (std::size_t characterIndex = 0u; characterIndex < storedLength; ++characterIndex)
    {
        EXPECT_EQ(record.message[characterIndex], 'A')
            << "unexpected character at index " << characterIndex;
    }
}

TEST(LogRecord, BuildFormattedProducesCorrectString)
{
    const LogRecord record = LogRecord::buildFormatted(
        LogSeverity::Info,
        "bid=%d ask=%d spread=%d",
        1500, 1502, 2);

    EXPECT_STREQ(record.message, "bid=1500 ask=1502 spread=2");
}

TEST(LogRecord, WallClockTimestampIsPositiveUnixEpochValue)
{
    const LogRecord record = LogRecord::build(LogSeverity::Info, "timestamp_test");

    // 2026-01-01 00:00:00 UTC in nanoseconds — any valid current timestamp
    // must be larger than this.
    constexpr int64_t kMinimumValidTimestampNanoseconds = 1'767'225'600LL * 1'000'000'000LL;
    EXPECT_GT(record.wallClockTimestampNanoseconds, kMinimumValidTimestampNanoseconds)
        << "wall clock timestamp must be a positive value after 2026-01-01";
}

TEST(LogRecord, EmptyMessageStringIsHandledSafely)
{
    const LogRecord record = LogRecord::build(LogSeverity::Debug, "");

    EXPECT_EQ(record.message[0], '\0')
        << "empty message must produce a null-terminated empty string";
}
