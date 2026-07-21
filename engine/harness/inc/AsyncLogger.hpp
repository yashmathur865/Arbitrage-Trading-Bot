#pragma once

// AsyncLogger.hpp — zero-syscall async logger for the hot path.
//
// Architecture:
//   Producer thread (hot path) calls logInfo() etc.
//     → constructs a LogRecord (snprintf into 192-byte fixed buffer)
//     → pushes it into SpscRing<LogRecord, 4096>   (~10–20 ns ring push)
//     → returns immediately — zero file I/O, zero syscalls on hot path.
//
//   Logger thread (background, cold path):
//     → drains the ring continuously
//     → formats each record as a human-readable line
//     → writes to the output file via fprintf
//
// Ring full behaviour: the record is dropped and the drop counter is
// incremented.  A context switch (~1–3 µs) costs more than any missed log
// on an HFT hot path; dropping is always preferred over stalling.
//
// Thread-safety model:
//   log*() methods — safe to call from ONE producer thread only (SPSC ring).
//   start() / stop() — call from the owner/control thread, not the producer.
//   logFatal()       — pushes the record (best-effort), drains the ring, then
//                      std::abort().  Safe even if called from the logger
//                      thread itself (no self-join).

#include "harness/inc/LogRecord.hpp"
#include "harness/inc/SpscRing.hpp"

#include <atomic>
#include <cstdio>
#include <string>
#include <string_view>
#include <thread>

namespace arbitrage::harness {

class AsyncLogger
{
    static constexpr std::size_t kRingCapacity = 4096u;

    std::string                        outputFilePath_;
    SpscRing<LogRecord, kRingCapacity> ring_;
    std::atomic<bool>                  stopRequested_{ false };
    std::atomic<uint64_t>              droppedLogCount_{ 0u };
    std::thread                        loggerThread_;
    std::FILE*                         outputFile_{ nullptr };

    // Runs on the logger thread — drains ring and writes records to file.
    void loggerThreadLoop() noexcept;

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

    // Signals the logger thread to stop, drains all remaining records, joins
    // the thread, flushes and closes the file.  Safe to call multiple times
    // (idempotent after the first call).
    void stop() noexcept;

    // Number of records dropped because the ring was full at push time.
    // Monotonically increasing; safe to read from any thread.
    [[nodiscard]] uint64_t droppedLogCount() const noexcept;

    // -----------------------------------------------------------------------
    // Hot-path log functions — called from the producer thread.
    //
    // Cost per call: ~30–60 ns for snprintf (message formatting) +
    //                ~10–20 ns for the ring push.
    //                Zero syscalls, zero file I/O on the calling thread.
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
