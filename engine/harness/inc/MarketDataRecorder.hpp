#pragma once

// MarketDataRecorder.hpp — async raw-message recorder and deterministic replay reader.
//
// Recorder (write path):
//   The I/O thread calls recordMessage() on every inbound WebSocket frame.
//   The call stamps rdtsc + wall clock, packs bytes into a RawMessageRecord,
//   and pushes it into an SpscRing.  Ring-full records are dropped and counted
//   (drop preferred over stalling the I/O thread).
//   A dedicated recorder thread drains the ring and fwrites fixed-size binary
//   records to a flat binary file named market_data_YYYY-MM-DD_HH-MM-SS.bin.
//
// Replay reader (read path):
//   MarketDataReplayReader opens a binary file and reads it back one record at
//   a time.  Fixed record size allows O(1) seek to any record by index.
//   Used in Phase B for deterministic order-book replay and in post-trade
//   analysis.
//
// Thread-safety model:
//   recordMessage() — safe to call from ONE producer thread only (SPSC).
//   start() / stop() — call from the owner/control thread.
//   All MarketDataReplayReader methods — single-threaded, read-only.

#include "harness/inc/RawMessageRecord.hpp"
#include "harness/inc/SpscRing.hpp"

#include <atomic>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

namespace arbitrage::harness {

// ---------------------------------------------------------------------------
class MarketDataRecorder
{
    static constexpr std::size_t kRingCapacity = 8192u;
    using RecordRing = SpscRing<RawMessageRecord, kRingCapacity>;

    std::string                               outputDirectoryPath_;
    std::string                               currentRecordingFilePath_;
    std::unique_ptr<RecordRing>               ring_;
    std::atomic<bool>                         stopRequested_{ false };
    std::atomic<uint64_t>                     recordsWrittenCount_{ 0u };
    std::atomic<uint64_t>                     droppedMessageCount_{ 0u };
    std::thread                               recorderThread_;
    std::FILE*                                outputFile_{ nullptr };

    // Recorder thread loop — drains the ring and fwrites to the binary file.
    void recorderThreadLoop() noexcept;

    // Writes one record to the binary file (recorder thread only).
    void writeRecordToFile(const RawMessageRecord& record) noexcept;

public:
    explicit MarketDataRecorder(std::string_view outputDirectoryPath);
    ~MarketDataRecorder();

    MarketDataRecorder(const MarketDataRecorder&)            = delete;
    MarketDataRecorder& operator=(const MarketDataRecorder&) = delete;

    // Opens a new binary recording file (named from the current wall time)
    // and launches the recorder thread.  Call once before recordMessage().
    void start();

    // Drains remaining records, joins the recorder thread, and closes the file.
    // Idempotent after the first call.
    void stop() noexcept;

    // -----------------------------------------------------------------------
    // recordMessage — I/O-thread facing.
    //
    // Stamps rdtsc + wall clock, packs bytes into a RawMessageRecord, and
    // pushes it into the ring.  If the ring is full the message is dropped
    // and droppedMessageCount_ is incremented — no blocking, no syscall.
    // -----------------------------------------------------------------------
    void recordMessage(std::string_view rawMessageBytes) noexcept;

    // Number of records successfully written to disk so far.
    [[nodiscard]] uint64_t recordsWrittenCount() const noexcept;

    // Number of messages dropped due to ring saturation.
    [[nodiscard]] uint64_t droppedMessageCount() const noexcept;

    // Full path of the binary file currently being written.
    // Empty string if start() has not been called.
    [[nodiscard]] std::string_view currentRecordingFilePath() const noexcept;
};

// ---------------------------------------------------------------------------
class MarketDataReplayReader
{
    std::FILE* inputFile_{ nullptr };
    uint64_t   totalRecordCount_{ 0u };

public:
    // Opens the binary file and computes totalRecordCount from the file size.
    explicit MarketDataReplayReader(std::string_view binaryFilePath);
    ~MarketDataReplayReader();

    MarketDataReplayReader(const MarketDataReplayReader&)            = delete;
    MarketDataReplayReader& operator=(const MarketDataReplayReader&) = delete;

    // Returns false if the file could not be opened or sized as a regular file.
    // Always check isValid() after construction before calling readNextRecord().
    [[nodiscard]] bool isValid() const noexcept { return inputFile_ != nullptr; }

    // Reads the next record into destinationRecord.
    // Returns false when all records have been exhausted or the reader is invalid.
    [[nodiscard]] bool readNextRecord(RawMessageRecord& destinationRecord) noexcept;

    // Total number of complete records in the file.
    [[nodiscard]] uint64_t totalRecordCount() const noexcept;

    // Seeks back to the first record.
    void rewind() noexcept;
};

}  // namespace arbitrage::harness
