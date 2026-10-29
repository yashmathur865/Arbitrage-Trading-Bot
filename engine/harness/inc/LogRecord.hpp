#pragma once

// LogRecord.hpp — fixed-size binary log record for the async logger ring.
//
// Every field is a plain POD type.  No std::string, no heap allocation.
// The message field is a null-terminated char array:
//   build()           — fills it with memcpy + manual null terminator (fast path).
//   buildFormatted()  — fills it with snprintf (formatted path, template — header only).
// Truncation on overflow is intentional and safe; silent overruns are not.
//
// sizeof(LogRecord) = int64_t(8) + LogSeverity(1) + char[192] = 201 bytes,
// padded by the compiler to 208 bytes (alignment 8).  Fits in 4 cache lines.

#include "harness/inc/CpuClock.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace arbitrage::harness {

enum class LogSeverity : uint8_t { Debug, Info, Warning, Error, Fatal };

struct LogRecord
{
    static constexpr std::size_t kMaximumMessageLength = 192u;

    int64_t     wallClockTimestampNanoseconds;
    LogSeverity severity;
    char        message[kMaximumMessageLength];

    // Construct a fixed-size record from a plain string without format machinery.
    [[nodiscard]] static LogRecord build(
        LogSeverity      logSeverity,
        std::string_view messageText) noexcept
    {
        LogRecord record;
        record.wallClockTimestampNanoseconds = readWallClockNanoseconds();
        record.severity                      = logSeverity;

        const std::size_t copyLength =
            std::min(messageText.size(), kMaximumMessageLength - 1u);
        std::memcpy(record.message, messageText.data(), copyLength);
        record.message[copyLength] = '\0';

        return record;
    }

    // -----------------------------------------------------------------------
    // buildFormatted — printf-style format string, snprintf into fixed buffer.
    // Template: must remain in the header so the compiler can instantiate it
    // for each unique argument list.  No heap allocation.  Truncates cleanly.
    // -----------------------------------------------------------------------
    template <typename... Arguments>
    [[nodiscard]] static LogRecord buildFormatted(
        LogSeverity  logSeverity,
        const char*  formatString,
        Arguments&&... arguments) noexcept
    {
        LogRecord record;
        record.wallClockTimestampNanoseconds = readWallClockNanoseconds();
        record.severity                      = logSeverity;
        std::snprintf(record.message,
                      kMaximumMessageLength,
                      formatString,
                      std::forward<Arguments>(arguments)...);
        return record;
    }
};

// Verified at compile time: the record fits within 4 × 64 = 256 bytes.
static_assert(sizeof(LogRecord) <= 256u,
    "LogRecord must fit within 4 cache lines (256 bytes)");

}  // namespace arbitrage::harness

