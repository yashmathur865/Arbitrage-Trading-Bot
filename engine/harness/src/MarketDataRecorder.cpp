#include "harness/inc/MarketDataRecorder.hpp"
#include "harness/inc/CpuClock.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstring>
#include <ctime>
#include <sys/stat.h>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace arbitrage::harness {

// ---------------------------------------------------------------------------
// File-local helpers
// ---------------------------------------------------------------------------

namespace {

// Builds a recording file path: "<directory>/market_data_YYYY-MM-DD_HH-MM-SS.bin"
[[nodiscard]] std::string buildRecordingFilePath(
    std::string_view directoryPath,
    int64_t          wallClockNanoseconds) noexcept
{
    const time_t secondsSinceEpoch =
        static_cast<time_t>(wallClockNanoseconds / 1'000'000'000LL);

    struct tm brokenDownTime{};
    gmtime_r(&secondsSinceEpoch, &brokenDownTime);

    char timestampPart[24];
    std::strftime(timestampPart, sizeof(timestampPart),
                  "%Y-%m-%d_%H-%M-%S", &brokenDownTime);

    return std::string{ directoryPath }
           + "/market_data_"
           + timestampPart
           + ".bin";
}

}  // namespace

// ---------------------------------------------------------------------------
// MarketDataRecorder — construction / destruction
// ---------------------------------------------------------------------------

MarketDataRecorder::MarketDataRecorder(std::string_view outputDirectoryPath)
    : outputDirectoryPath_{ outputDirectoryPath }
    , ring_{ std::make_unique<RecordRing>() }
{}

MarketDataRecorder::~MarketDataRecorder()
{
    stop();
}

// ---------------------------------------------------------------------------
// start
// ---------------------------------------------------------------------------

void MarketDataRecorder::start()
{
    assert(outputFile_         == nullptr && "MarketDataRecorder::start() called twice");
    assert(!recorderThread_.joinable()    && "MarketDataRecorder::start() called twice");

    currentRecordingFilePath_ = buildRecordingFilePath(
        outputDirectoryPath_, readWallClockNanoseconds());

    outputFile_ = std::fopen(currentRecordingFilePath_.c_str(), "wb");
    if (outputFile_ == nullptr)
    {
        std::fprintf(stderr,
                     "FATAL MarketDataRecorder: failed to open recording file: %s\n",
                     currentRecordingFilePath_.c_str());
        std::abort();
    }

    stopRequested_.store(false, std::memory_order_relaxed);
    recorderThread_ = std::thread([this]() noexcept { recorderThreadLoop(); });
}

// ---------------------------------------------------------------------------
// stop — drain ring, join thread, close file.  Idempotent.
// ---------------------------------------------------------------------------

void MarketDataRecorder::stop() noexcept
{
    if (!recorderThread_.joinable())
        return;

    stopRequested_.store(true, std::memory_order_release);
    recorderThread_.join();

    if (outputFile_ != nullptr)
    {
        std::fflush(outputFile_);
        std::fclose(outputFile_);
        outputFile_ = nullptr;
    }
}

// ---------------------------------------------------------------------------
// Recorder thread
// ---------------------------------------------------------------------------

void MarketDataRecorder::recorderThreadLoop() noexcept
{
    RawMessageRecord record;

    while (true)
    {
        if (ring_->tryPop(record))
        {
            writeRecordToFile(record);
        }
        else if (stopRequested_.load(std::memory_order_acquire))
        {
            // Drain records that arrived between the last tryPop and the stop signal.
            while (ring_->tryPop(record))
                writeRecordToFile(record);

            break;
        }
        else
        {
            // Ring is empty — flush any buffered binary records to disk so they
            // appear in the file during sparse market-data periods and survive
            // an unexpected engine crash.
            if (outputFile_ != nullptr)
                std::fflush(outputFile_);

            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
    }
}

void MarketDataRecorder::writeRecordToFile(const RawMessageRecord& record) noexcept
{
    std::fwrite(&record, sizeof(RawMessageRecord), 1u, outputFile_);
    recordsWrittenCount_.fetch_add(1u, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// recordMessage — I/O-thread facing
// ---------------------------------------------------------------------------

void MarketDataRecorder::recordMessage(std::string_view rawMessageBytes) noexcept
{
    // Zero-initialize the entire struct so padding bytes and the unused tail
    // of rawMessageBytes are deterministic (all zeros) across runs.  Without
    // this, fwrite writes stack garbage into the binary file, breaking the
    // byte-for-byte determinism required for reproducible replay checksums.
    RawMessageRecord record{};
    record.receiveTimestampTicks         = readCurrentTimestamp().ticks;
    record.wallClockTimestampNanoseconds = readWallClockNanoseconds();

    const std::size_t copyLength =
        std::min(rawMessageBytes.size(), RawMessageRecord::kMaximumRawMessageBytes);
    record.messageLengthBytes = static_cast<uint32_t>(copyLength);
    record.wasTruncated       = (rawMessageBytes.size() > RawMessageRecord::kMaximumRawMessageBytes);
    std::memcpy(record.rawMessageBytes, rawMessageBytes.data(), copyLength);

    if (!ring_->tryPush(record)) [[unlikely]]
        droppedMessageCount_.fetch_add(1u, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------

uint64_t MarketDataRecorder::recordsWrittenCount() const noexcept
{
    return recordsWrittenCount_.load(std::memory_order_relaxed);
}

uint64_t MarketDataRecorder::droppedMessageCount() const noexcept
{
    return droppedMessageCount_.load(std::memory_order_relaxed);
}

std::string_view MarketDataRecorder::currentRecordingFilePath() const noexcept
{
    return currentRecordingFilePath_;
}

// ---------------------------------------------------------------------------
// MarketDataReplayReader — construction / destruction
// ---------------------------------------------------------------------------

MarketDataReplayReader::MarketDataReplayReader(std::string_view binaryFilePath)
{
    inputFile_ = std::fopen(std::string{ binaryFilePath }.c_str(), "rb");
    if (inputFile_ == nullptr)
    {
        std::fprintf(stderr,
                     "MarketDataReplayReader: failed to open file: %s\n",
                     std::string{ binaryFilePath }.c_str());
        totalRecordCount_ = 0u;
        return;
    }

#ifdef _WIN32
    struct _stat64 fileStatus{};
    const bool sizeAvailable = ::_fstat64(::_fileno(inputFile_), &fileStatus) == 0 &&
                               (fileStatus.st_mode & _S_IFMT) == _S_IFREG;
#else
    struct stat fileStatus{};
    static_assert(sizeof(fileStatus.st_size) >= sizeof(int64_t));
    const bool sizeAvailable = ::fstat(::fileno(inputFile_), &fileStatus) == 0 &&
                               S_ISREG(fileStatus.st_mode);
#endif
    if (!sizeAvailable || fileStatus.st_size < 0)
    {
        std::fprintf(stderr, "MarketDataReplayReader: cannot size recording file\n");
        std::fclose(inputFile_);
        inputFile_ = nullptr;
        return;
    }
    totalRecordCount_ = static_cast<uint64_t>(fileStatus.st_size) / sizeof(RawMessageRecord);
}

MarketDataReplayReader::~MarketDataReplayReader()
{
    if (inputFile_ != nullptr)
    {
        std::fclose(inputFile_);
        inputFile_ = nullptr;
    }
}

// ---------------------------------------------------------------------------
// readNextRecord
// ---------------------------------------------------------------------------

bool MarketDataReplayReader::readNextRecord(RawMessageRecord& destinationRecord) noexcept
{
    if (inputFile_ == nullptr)
    {
        return false;
    }
    return std::fread(&destinationRecord, sizeof(RawMessageRecord), 1u, inputFile_) == 1u;
}

// ---------------------------------------------------------------------------
// totalRecordCount
// ---------------------------------------------------------------------------

uint64_t MarketDataReplayReader::totalRecordCount() const noexcept
{
    return totalRecordCount_;
}

// ---------------------------------------------------------------------------
// rewind
// ---------------------------------------------------------------------------

void MarketDataReplayReader::rewind() noexcept
{
    if (inputFile_ != nullptr)
    {
        std::rewind(inputFile_);
    }
}

}  // namespace arbitrage::harness
