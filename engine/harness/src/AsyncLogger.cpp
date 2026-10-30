#include "harness/inc/AsyncLogger.hpp"

#include <cassert>
#include <chrono>
#include <cinttypes>
#include <cstdlib>
#include <cstring>
#include <ctime>

namespace arbitrage::harness {

// ---------------------------------------------------------------------------
// File-local helpers (logger thread only)
// ---------------------------------------------------------------------------

namespace {

[[nodiscard]] const char* severityToString(LogSeverity severity) noexcept
{
    switch (severity)
    {
        case LogSeverity::Debug:   return "DEBUG  ";
        case LogSeverity::Info:    return "INFO   ";
        case LogSeverity::Warning: return "WARNING";
        case LogSeverity::Error:   return "ERROR  ";
        case LogSeverity::Fatal:   return "FATAL  ";
    }
    return "UNKNOWN";
}

// Converts a Unix nanosecond timestamp to an ISO-8601 UTC string.
// Output format: "2026-07-21T10:30:00.000000000Z"
// Buffer must be at least 40 bytes.
void formatWallClockTimestamp(int64_t nanoseconds,
                              char*   buffer,
                              std::size_t bufferSize) noexcept
{
    const time_t  secondsSinceEpoch    = static_cast<time_t>(nanoseconds / 1'000'000'000LL);
    int64_t remainingNanoseconds        = nanoseconds % 1'000'000'000LL;

    // C++ truncates division toward zero: a negative nanosecond value (e.g.
    // from a misconfigured system clock) yields a negative remainder.  Guard
    // so the sub-second field is always in [0, 999999999].
    if (remainingNanoseconds < 0)
        remainingNanoseconds += 1'000'000'000LL;

    struct tm brokenDownTime{};
    gmtime_r(&secondsSinceEpoch, &brokenDownTime);

    char secondsPart[24];
    std::strftime(secondsPart, sizeof(secondsPart), "%Y-%m-%dT%H:%M:%S", &brokenDownTime);

    std::snprintf(buffer, bufferSize,
                  "%s.%09" PRId64 "Z",
                  secondsPart,
                  remainingNanoseconds);
}

}  // namespace

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

AsyncLogger::AsyncLogger(std::string_view outputFilePath)
    : outputFilePath_{ outputFilePath }
{}

AsyncLogger::~AsyncLogger()
{
    stop();
}

// ---------------------------------------------------------------------------
// start
// ---------------------------------------------------------------------------

void AsyncLogger::start()
{
    assert(outputFile_     == nullptr   && "AsyncLogger::start() called twice");
    assert(!loggerThread_.joinable()    && "AsyncLogger::start() called twice");

    outputFile_ = std::fopen(outputFilePath_.c_str(), "w");
    if (outputFile_ == nullptr)
    {
        std::fprintf(stderr,
                     "FATAL AsyncLogger: failed to open output file: %s\n",
                     outputFilePath_.c_str());
        std::abort();
    }

    stopRequested_.store(false, std::memory_order_relaxed);
    loggerThread_ = std::thread([this]() noexcept { loggerThreadLoop(); });
}

// ---------------------------------------------------------------------------
// stop — drain ring, join thread, close file.  Idempotent.
// ---------------------------------------------------------------------------

void AsyncLogger::stop() noexcept
{
    if (!loggerThread_.joinable())
        return;

    stopRequested_.store(true, std::memory_order_release);
    loggerThread_.join();

    if (outputFile_ != nullptr)
    {
        std::fflush(outputFile_);
        std::fclose(outputFile_);
        outputFile_ = nullptr;
    }
}

// ---------------------------------------------------------------------------
// Logger thread
// ---------------------------------------------------------------------------

void AsyncLogger::loggerThreadLoop() noexcept
{
    while (true)
    {
        if (drainOnce())
            continue;
        if (stopRequested_.load(std::memory_order_acquire))
        {
            while (drainOnce()) {}
            break;
        }
        else
        {
            // Ring empty and not stopping — flush any buffered output so log
            // lines appear on disk promptly during quiet periods, then sleep.
            if (outputFile_ != nullptr)
                std::fflush(outputFile_);

            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
    }
}

void AsyncLogger::writeRecordToFile(const LogRecord& record) noexcept
{
    if (outputFile_ == nullptr)
    {
        droppedLogCount_.fetch_add(1u, std::memory_order_relaxed);
        return;
    }
    char timestampBuffer[40];
    formatWallClockTimestamp(record.wallClockTimestampNanoseconds,
                             timestampBuffer,
                             sizeof(timestampBuffer));

    std::fprintf(outputFile_,
                 "[%s] [%s] %s\n",
                 timestampBuffer,
                 severityToString(record.severity),
                 record.message);
}

// ---------------------------------------------------------------------------
// droppedLogCount
// ---------------------------------------------------------------------------

uint64_t AsyncLogger::droppedLogCount() const noexcept
{
    return droppedLogCount_.load(std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// Producer-side push helper
// ---------------------------------------------------------------------------

void AsyncLogger::pushRecord(LogRecord record) noexcept
{
    if (stopRequested_.load(std::memory_order_acquire))
    {
        droppedLogCount_.fetch_add(1u, std::memory_order_relaxed);
        return;
    }
    // Drop instead of blocking: a context switch (~1–3 µs) is orders of
    // magnitude more expensive than a missed log entry on the hot path.
    LogRing* ring = producerRing();
    if (ring == nullptr || !ring->tryPush(record)) [[unlikely]]
        droppedLogCount_.fetch_add(1u, std::memory_order_relaxed);
}

AsyncLogger::LogRing* AsyncLogger::producerRing()
{
    static std::atomic<uint64_t> nextProducerId{ 1u };
    thread_local const uint64_t producerId = nextProducerId.fetch_add(1u, std::memory_order_relaxed);
    thread_local uint64_t cachedLoggerId = 0u;
    thread_local LogRing* cachedRing = nullptr;
    if (cachedLoggerId == loggerId_)
        return cachedRing;

    std::lock_guard<std::mutex> lock(producerMutex_);
    const std::size_t count = producerCount_.load(std::memory_order_relaxed);
    cachedRing = nullptr;
    for (std::size_t producerIndex = 0u; producerIndex < count; ++producerIndex)
    {
        if (producerIds_[producerIndex] == producerId)
        {
            cachedRing = rings_[producerIndex].get();
            break;
        }
    }
    if (cachedRing == nullptr && count < kMaximumProducers)
    {
        rings_[count] = std::make_unique<LogRing>();
        producerIds_[count] = producerId;
        cachedRing = rings_[count].get();
        producerCount_.store(count + 1u, std::memory_order_release);
    }
    cachedLoggerId = loggerId_;
    return cachedRing;
}

bool AsyncLogger::drainOnce() noexcept
{
    bool consumed = false;
    LogRecord record;
    const std::size_t count = producerCount_.load(std::memory_order_acquire);
    for (std::size_t producerIndex = 0u; producerIndex < count; ++producerIndex)
    {
        if (rings_[producerIndex]->tryPop(record))
        {
            writeRecordToFile(record);
            consumed = true;
        }
    }
    return consumed;
}

// ---------------------------------------------------------------------------
// Producer-side log functions
// ---------------------------------------------------------------------------

void AsyncLogger::logDebug(std::string_view message) noexcept
{
    pushRecord(LogRecord::build(LogSeverity::Debug, message));
}

void AsyncLogger::logInfo(std::string_view message) noexcept
{
    pushRecord(LogRecord::build(LogSeverity::Info, message));
}

void AsyncLogger::logWarning(std::string_view message) noexcept
{
    pushRecord(LogRecord::build(LogSeverity::Warning, message));
}

void AsyncLogger::logError(std::string_view message) noexcept
{
    pushRecord(LogRecord::build(LogSeverity::Error, message));
}

void AsyncLogger::logFatal(std::string_view message) noexcept
{
    const LogRecord fatalRecord = LogRecord::build(LogSeverity::Fatal, message);
    std::fprintf(stderr, "FATAL AsyncLogger: %s\n", fatalRecord.message);
    // Best-effort push: if the ring is full the fatal record is dropped.
    // We are aborting immediately after — data loss is acceptable here.
    pushRecord(fatalRecord);

    // Guard against self-join: if logFatal() is somehow called from the logger
    // thread itself (e.g. via a signal handler), calling stop() would invoke
    // loggerThread_.join() on the current thread — undefined behaviour.
    // In that case, drain the ring directly on this thread instead.
    if (loggerThread_.joinable() &&
        loggerThread_.get_id() == std::this_thread::get_id())
    {
        while (drainOnce()) {}

        if (outputFile_ != nullptr)
        {
            std::fflush(outputFile_);
            std::fclose(outputFile_);
            outputFile_ = nullptr;
        }
    }
    else
    {
        stop();  // signal + join logger thread + flush + close
    }

    std::abort();
}

}  // namespace arbitrage::harness
