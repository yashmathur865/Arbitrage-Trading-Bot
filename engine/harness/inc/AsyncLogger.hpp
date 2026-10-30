#pragma once

// AsyncLogger.hpp — asynchronous logging with a separate SPSC ring per producer.
//
// Architecture:
//   Producer threads build fixed-size records and enqueue them in their own rings.
//   Plain messages are copied; formatted messages use snprintf on the producer.
//
//   Logger thread (background, cold path):
//     → drains all producer rings round-robin, preserving FIFO within each ring
//     → formats each record as a human-readable line
//     → writes to the output file via fprintf
//
// Full rings and exhausted producer capacity drop records and increment a counter.
// Eight distinct producers are supported over the logger lifetime; slots are not recycled.
//
// Thread-safety model:
//   log*() methods — each producer thread has a separate SPSC ring.
//   start() / stop() — one lifecycle owner; stop/join producers before stop().
//   logFatal()       — pushes the record (best-effort), drains the ring, then
//                      std::abort().  Safe even if called from the logger
//                      thread itself (no self-join).

#include "harness/inc/LogRecord.hpp"
#include "harness/inc/SpscRing.hpp"

#include <atomic>
#include <array>
#include <memory>
#include <mutex>
#include <cstdio>
#include <string>
#include <string_view>
#include <thread>

namespace arbitrage::harness {

class AsyncLogger
{
    static constexpr std::size_t kRingCapacity = 4096u;
    static constexpr std::size_t kMaximumProducers = 8u;
    using LogRing = SpscRing<LogRecord, kRingCapacity>;

    std::string                        outputFilePath_;
    inline static std::atomic<uint64_t> nextLoggerId_{ 1u };
    const uint64_t loggerId_{ nextLoggerId_.fetch_add(1u, std::memory_order_relaxed) };
    std::array<std::unique_ptr<LogRing>, kMaximumProducers> rings_{};
    std::array<uint64_t, kMaximumProducers> producerIds_{};
    std::atomic<std::size_t> producerCount_{ 0u };
    std::mutex producerMutex_;
    std::atomic<bool>                  stopRequested_{ true };
    std::atomic<uint64_t>              droppedLogCount_{ 0u };
    std::thread                        loggerThread_;
    std::FILE*                         outputFile_{ nullptr };

    // Runs on the logger thread — drains ring and writes records to file.
    void loggerThreadLoop() noexcept;
    [[nodiscard]] LogRing* producerRing();
    [[nodiscard]] bool drainOnce() noexcept;

    // Formats and writes one record as a text line (logger thread only).
    void writeRecordToFile(const LogRecord& record) noexcept;

    // Attempts to push a record into the ring.  If the ring is full the
    // record is dropped and droppedLogCount_ is incremented — no blocking,
    // no syscall, no stall of the calling thread.
    void pushRecord(LogRecord record) noexcept;

public:
    explicit AsyncLogger(std::string_view outputFilePath);
    ~AsyncLogger();

    AsyncLogger(const AsyncLogger&)            = delete;
    AsyncLogger& operator=(const AsyncLogger&) = delete;

    // Opens the output file and launches the logger thread.
    // Must be called exactly once before any log*() call.
    void start();

    // Call after producers stop logging. Drains all rings, joins
    // the thread, flushes and closes the file.  Safe to call multiple times
    // (idempotent after the first call).
    void stop() noexcept;

    // Records dropped due to queue/capacity limits or logging outside start/stop.
    // Monotonically increasing; safe to read from any thread.
    [[nodiscard]] uint64_t droppedLogCount() const noexcept;

    // -----------------------------------------------------------------------
    // Hot-path log functions — called from the producer thread.
    //
    // First use registers and allocates a producer ring. Subsequent calls use
    // a TLS cache; formatting and timestamp costs depend on the platform.
    // -----------------------------------------------------------------------
    void logDebug  (std::string_view message) noexcept;
    void logInfo   (std::string_view message) noexcept;
    void logWarning(std::string_view message) noexcept;
    void logError  (std::string_view message) noexcept;

    // Pushes a Fatal record, drains the ring via stop(), then calls std::abort().
    // This function never returns.
    [[noreturn]] void logFatal(std::string_view message) noexcept;

    // Formatted log — printf-style syntax, snprintf into the fixed buffer.
    // No heap allocation.  For occasional diagnostic messages, not tight loops.
    template <typename... Arguments>
    void logInfoFormatted(const char* formatString, Arguments&&... arguments) noexcept
    {
        pushRecord(LogRecord::buildFormatted(
            LogSeverity::Info, formatString,
            std::forward<Arguments>(arguments)...));
    }
};

}  // namespace arbitrage::harness
