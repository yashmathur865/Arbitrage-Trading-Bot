#include <gtest/gtest.h>

#include "harness/inc/MarketDataRecorder.hpp"

#include <cstring>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

// MarketDataRecorderTests.cpp — validates the recorder ring, binary file output,
// replay reader byte-for-byte correctness, record counting, rewind, and the
// total-accounting invariant (written + dropped == total sent).
//
// The recorder owns its large ring on the heap, independently of object placement.

using arbitrage::harness::MarketDataRecorder;
using arbitrage::harness::MarketDataReplayReader;
using arbitrage::harness::RawMessageRecord;

namespace {

struct TemporaryReplayFile
{
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("arbitrage_replay_" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()) + ".bin");

    ~TemporaryReplayFile()
    {
        std::error_code error;
        std::filesystem::remove(path, error);
    }
};

}

TEST(MarketDataRecorder, StackConstructionKeepsRingStorageOffStack)
{
    static_assert(sizeof(MarketDataRecorder) < 4096u);
    MarketDataRecorder recorder{ "/tmp" };
    recorder.start();
    recorder.recordMessage("stack_constructed_recorder");
    recorder.stop();
    EXPECT_EQ(recorder.recordsWrittenCount(), 1u);
}

TEST(MarketDataReplayReader, CountsSparseRecordingBeyondTwoGiBAndKeepsReadPosition)
{
    TemporaryReplayFile file;
    RawMessageRecord expected{};
    expected.messageLengthBytes = 1u;
    expected.rawMessageBytes[0] = 'X';
    {
        std::ofstream output{ file.path, std::ios::binary };
        ASSERT_TRUE(output);
        output.write(reinterpret_cast<const char*>(&expected), sizeof(expected));
        ASSERT_TRUE(output);
    }
    constexpr uint64_t kFileSize = (uint64_t{ 1u } << 31u) + 12345u;
    std::error_code error;
    std::filesystem::resize_file(file.path, kFileSize, error);
    ASSERT_FALSE(error) << error.message();

    MarketDataReplayReader reader{ file.path.string() };
    ASSERT_TRUE(reader.isValid());
    EXPECT_EQ(reader.totalRecordCount(), kFileSize / sizeof(RawMessageRecord));
    RawMessageRecord actual{};
    ASSERT_TRUE(reader.readNextRecord(actual));
    EXPECT_EQ(actual.messageLengthBytes, 1u);
    EXPECT_EQ(actual.rawMessageBytes[0], 'X');
    reader.rewind();
    ASSERT_TRUE(reader.readNextRecord(actual));
    EXPECT_EQ(actual.rawMessageBytes[0], 'X');
}

TEST(MarketDataReplayReader, CountsOnlyCompleteRecords)
{
    TemporaryReplayFile file;
    {
        std::ofstream output{ file.path, std::ios::binary };
        RawMessageRecord record{};
        output.write(reinterpret_cast<const char*>(&record), sizeof(record));
        output.put('X');
        ASSERT_TRUE(output);
    }
    MarketDataReplayReader reader{ file.path.string() };
    ASSERT_TRUE(reader.isValid());
    EXPECT_EQ(reader.totalRecordCount(), 1u);
    RawMessageRecord record{};
    EXPECT_TRUE(reader.readNextRecord(record));
    EXPECT_FALSE(reader.readNextRecord(record));
}

TEST(MarketDataReplayReader, EmptyRegularFileIsValid)
{
    TemporaryReplayFile file;
    { std::ofstream output{ file.path, std::ios::binary }; ASSERT_TRUE(output); }
    MarketDataReplayReader reader{ file.path.string() };
    EXPECT_TRUE(reader.isValid());
    EXPECT_EQ(reader.totalRecordCount(), 0u);
    RawMessageRecord record{};
    EXPECT_FALSE(reader.readNextRecord(record));
}

TEST(MarketDataReplayReader, RejectsMissingFilesAndDirectories)
{
    TemporaryReplayFile missing;
    MarketDataReplayReader missingReader{ missing.path.string() };
    EXPECT_FALSE(missingReader.isValid());
    MarketDataReplayReader directoryReader{ std::filesystem::temp_directory_path().string() };
    EXPECT_FALSE(directoryReader.isValid());
    EXPECT_EQ(directoryReader.totalRecordCount(), 0u);
    RawMessageRecord record{};
    EXPECT_FALSE(directoryReader.readNextRecord(record));
    directoryReader.rewind();
}

// ---------------------------------------------------------------------------

TEST(MarketDataRecorder, StartAndStopDoNotCrash)
{
    auto recorder = std::make_unique<MarketDataRecorder>("/tmp");
    recorder->start();
    recorder->stop();
}

TEST(MarketDataRecorder, StopIsIdempotent)
{
    auto recorder = std::make_unique<MarketDataRecorder>("/tmp");
    recorder->start();
    recorder->stop();
    recorder->stop();  // second call must not crash or deadlock
}

TEST(MarketDataRecorder, CurrentRecordingFilePathIsSetAfterStart)
{
    auto recorder = std::make_unique<MarketDataRecorder>("/tmp");
    EXPECT_TRUE(recorder->currentRecordingFilePath().empty())
        << "path must be empty before start()";

    recorder->start();
    EXPECT_FALSE(recorder->currentRecordingFilePath().empty())
        << "path must be populated after start()";
    EXPECT_NE(recorder->currentRecordingFilePath().find("market_data_"), std::string::npos)
        << "filename must contain the 'market_data_' prefix";

    recorder->stop();
}

TEST(MarketDataRecorder, DroppedMessageCounterStartsAtZero)
{
    auto recorder = std::make_unique<MarketDataRecorder>("/tmp");
    recorder->start();
    recorder->stop();
    EXPECT_EQ(recorder->droppedMessageCount(), 0u);
}

TEST(MarketDataRecorder, RecordsWrittenCountMatchesMessagesRecorded)
{
    auto recorder = std::make_unique<MarketDataRecorder>("/tmp");
    recorder->start();

    constexpr uint64_t kMessageCount = 100u;
    for (uint64_t messageIndex = 0u; messageIndex < kMessageCount; ++messageIndex)
        recorder->recordMessage("BTC/USDT bid=50000 ask=50001");

    recorder->stop();

    // stop() drains the ring — all pushed records must be on disk.
    EXPECT_EQ(recorder->recordsWrittenCount(), kMessageCount);
}

TEST(MarketDataRecorder, ReplayReaderRecoversBytesIdenticallyForSmallBatch)
{
    // Record a known payload and verify byte-for-byte fidelity.
    constexpr std::string_view kPayload  = "ETH/USDT depth update seq=12345";
    constexpr uint64_t         kCount    = 1000u;

    auto recorder = std::make_unique<MarketDataRecorder>("/tmp");
    recorder->start();

    for (uint64_t messageIndex = 0u; messageIndex < kCount; ++messageIndex)
        recorder->recordMessage(kPayload);

    recorder->stop();

    const std::string filePath{ recorder->currentRecordingFilePath() };

    // Replay and verify.
    MarketDataReplayReader reader{ filePath };

    EXPECT_EQ(reader.totalRecordCount(), kCount)
        << "replay reader must see all " << kCount << " written records";

    RawMessageRecord record;
    uint64_t         verifiedCount = 0u;
    while (reader.readNextRecord(record))
    {
        ASSERT_EQ(record.messageLengthBytes, static_cast<uint32_t>(kPayload.size()))
            << "recorded length must match original at record " << verifiedCount;
        ASSERT_FALSE(record.wasTruncated)
            << "short message must not be flagged as truncated";
        ASSERT_EQ(std::memcmp(record.rawMessageBytes, kPayload.data(), kPayload.size()), 0)
            << "raw bytes must match payload at record " << verifiedCount;
        ++verifiedCount;
    }

    EXPECT_EQ(verifiedCount, kCount);
}

TEST(MarketDataRecorder, LongMessageIsTruncatedAndFlagged)
{
    const std::string oversizedMessage(2048u, 'X');

    auto recorder = std::make_unique<MarketDataRecorder>("/tmp");
    recorder->start();
    recorder->recordMessage(oversizedMessage);
    recorder->stop();

    const std::string filePath{ recorder->currentRecordingFilePath() };
    MarketDataReplayReader reader{ filePath };

    ASSERT_EQ(reader.totalRecordCount(), 1u);

    RawMessageRecord record;
    ASSERT_TRUE(reader.readNextRecord(record));

    EXPECT_TRUE(record.wasTruncated)
        << "message exceeding kMaximumRawMessageBytes must set wasTruncated";
    EXPECT_EQ(record.messageLengthBytes, RawMessageRecord::kMaximumRawMessageBytes)
        << "truncated message must store exactly kMaximumRawMessageBytes bytes";
}

TEST(MarketDataRecorder, ReplayReaderRewindAllowsRereading)
{
    auto recorder = std::make_unique<MarketDataRecorder>("/tmp");
    recorder->start();
    recorder->recordMessage("rewind_test_payload");
    recorder->stop();

    const std::string filePath{ recorder->currentRecordingFilePath() };
    MarketDataReplayReader reader{ filePath };

    RawMessageRecord firstRead;
    ASSERT_TRUE(reader.readNextRecord(firstRead));

    reader.rewind();

    RawMessageRecord secondRead;
    ASSERT_TRUE(reader.readNextRecord(secondRead));

    EXPECT_EQ(firstRead.messageLengthBytes, secondRead.messageLengthBytes);
    EXPECT_EQ(firstRead.receiveTimestampTicks, secondRead.receiveTimestampTicks);
    EXPECT_EQ(std::memcmp(firstRead.rawMessageBytes,
                          secondRead.rawMessageBytes,
                          firstRead.messageLengthBytes), 0)
        << "record read after rewind must be identical to the first read";
}

TEST(MarketDataRecorder, AllMessagesAccountedForUnderHighLoad)
{
    // Invariant regardless of ring saturation:
    //   records_written + records_dropped == total_sent
    constexpr uint64_t kMessageCount = 100'000u;

    auto recorder = std::make_unique<MarketDataRecorder>("/tmp");
    recorder->start();

    for (uint64_t messageIndex = 0u; messageIndex < kMessageCount; ++messageIndex)
        recorder->recordMessage("BTC/USDT tick");

    recorder->stop();

    const uint64_t writtenCount = recorder->recordsWrittenCount();
    const uint64_t droppedCount = recorder->droppedMessageCount();

    EXPECT_EQ(writtenCount + droppedCount, kMessageCount)
        << "every message must be either on disk or counted as dropped — "
           "no silent loss (written=" << writtenCount
        << ", dropped=" << droppedCount << ")";
}
