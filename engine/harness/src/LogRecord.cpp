#include "harness/inc/LogRecord.hpp"

#include <algorithm>
#include <cstring>

namespace arbitrage::harness {

LogRecord LogRecord::build(LogSeverity logSeverity, std::string_view messageText) noexcept
{
    LogRecord record;
    record.wallClockTimestampNanoseconds = readWallClockNanoseconds();
    record.severity                      = logSeverity;

    // memcpy + explicit null terminator: no format machinery, no truncation
    // warning from the compiler, and faster than snprintf for a plain copy.
    const std::size_t copyLength =
        std::min(messageText.size(), kMaximumMessageLength - 1u);
    std::memcpy(record.message, messageText.data(), copyLength);
    record.message[copyLength] = '\0';

    return record;
}

}  // namespace arbitrage::harness
