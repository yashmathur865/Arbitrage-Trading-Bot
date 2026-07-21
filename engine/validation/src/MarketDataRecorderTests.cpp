#include <gtest/gtest.h>

#include "harness/inc/MarketDataRecorder.hpp"

#include <cstring>
#include <memory>
#include <string>

// MarketDataRecorderTests.cpp — validates the recorder ring, binary file output,
// replay reader byte-for-byte correctness, record counting, rewind, and the
// total-accounting invariant (written + dropped == total sent).
//
// MarketDataRecorder contains an ~8 MB ring buffer: tests allocate it on the
// heap via std::make_unique to avoid overflowing the test thread's stack.

using arbitrage::harness::MarketDataRecorder;
using arbitrage::harness::MarketDataReplayReader;
using arbitrage::harness::RawMessageRecord;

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
