#include <gtest/gtest.h>

#include "harness/inc/AsyncLogger.hpp"

#include <chrono>
#include <array>
#include <barrier>
#include <fstream>
#include <optional>
#include <string>
#include <thread>

// AsyncLoggerTests.cpp — validates the async logger ring, file output,
// all severity levels, formatted logging, zero-drop throughput, and fatal abort.

using arbitrage::harness::AsyncLogger;

// ---------------------------------------------------------------------------
// File-reading helpers (cold path, test-only)
// ---------------------------------------------------------------------------

namespace {

// Counts the number of newline-terminated lines in a file.
[[nodiscard]] std::size_t countLinesInFile(const std::string& filePath)
{
    std::ifstream fileStream{ filePath };
    std::size_t   lineCount = 0u;
    std::string   line;
    while (std::getline(fileStream, line))
        ++lineCount;
    return lineCount;
}

// Returns true if any line in the file contains the given substring.
[[nodiscard]] bool fileContainsSubstring(const std::string& filePath,
                                          const std::string& substring)
{
    std::ifstream fileStream{ filePath };
    std::string   line;
    while (std::getline(fileStream, line))
    {
        if (line.find(substring) != std::string::npos)
            return true;
    }
    return false;
}

}  // namespace

// ---------------------------------------------------------------------------

TEST(AsyncLogger, StartAndStopDoNotCrash)
{
    AsyncLogger logger{ "/tmp/arbitrage_test_start_stop.log" };
    logger.start();
    logger.stop();
}

TEST(AsyncLogger, StopIsIdempotent)
{
    AsyncLogger logger{ "/tmp/arbitrage_test_idempotent_stop.log" };
    logger.start();
    logger.stop();
    logger.stop();  // second call must not crash or deadlock
}

TEST(AsyncLogger, LogInfoMessageAppearsInOutputFile)
{
    const std::string filePath{ "/tmp/arbitrage_test_log_info.log" };

    {
        AsyncLogger logger{ filePath };
        logger.start();
        logger.logInfo("order_book_synchronised");
        logger.stop();
    }

    EXPECT_TRUE(fileContainsSubstring(filePath, "order_book_synchronised"))
        << "logInfo message must appear verbatim in the output file";
    EXPECT_TRUE(fileContainsSubstring(filePath, "INFO"))
        << "severity label INFO must appear in the output file";
}

TEST(AsyncLogger, AllSeverityLabelsAppearInOutputFile)
{
    const std::string filePath{ "/tmp/arbitrage_test_severities.log" };

    {
        AsyncLogger logger{ filePath };
        logger.start();
        logger.logDebug  ("debug_event");
        logger.logInfo   ("info_event");
        logger.logWarning("warning_event");
        logger.logError  ("error_event");
        logger.stop();
    }

    EXPECT_TRUE(fileContainsSubstring(filePath, "debug_event"));
    EXPECT_TRUE(fileContainsSubstring(filePath, "info_event"));
    EXPECT_TRUE(fileContainsSubstring(filePath, "warning_event"));
    EXPECT_TRUE(fileContainsSubstring(filePath, "error_event"));
    EXPECT_TRUE(fileContainsSubstring(filePath, "DEBUG"));
    EXPECT_TRUE(fileContainsSubstring(filePath, "WARNING"));
    EXPECT_TRUE(fileContainsSubstring(filePath, "ERROR"));
}

TEST(AsyncLogger, LogFormattedWritesFormattedContentToFile)
{
    const std::string filePath{ "/tmp/arbitrage_test_formatted.log" };

    {
        AsyncLogger logger{ filePath };
        logger.start();
        logger.logInfoFormatted("bid=%d ask=%d spread=%d", 100, 102, 2);
        logger.stop();
    }

    EXPECT_TRUE(fileContainsSubstring(filePath, "bid=100 ask=102 spread=2"))
        << "formatted message must appear verbatim in the output file";
}

TEST(AsyncLogger, OutputFileContainsIso8601Timestamp)
{
    const std::string filePath{ "/tmp/arbitrage_test_timestamp.log" };

    {
        AsyncLogger logger{ filePath };
        logger.start();
        logger.logInfo("timestamp_probe");
        logger.stop();
    }

    // The ISO-8601 UTC format written by writeRecordToFile contains a 'T'
    // separator and ends with 'Z'.  Just check those structural markers.
    EXPECT_TRUE(fileContainsSubstring(filePath, "T"))
        << "timestamp must contain the ISO-8601 date/time separator 'T'";
    EXPECT_TRUE(fileContainsSubstring(filePath, "Z"))
        << "timestamp must end with 'Z' for UTC";
}

TEST(AsyncLogger, DroppedRecordsCounterIsZeroWhenRingIsNotFull)
{
    // A single message in an empty ring must not be dropped.
    AsyncLogger logger{ "/tmp/arbitrage_test_drop_zero.log" };
    logger.start();
    logger.logInfo("single_message");
    logger.stop();

    EXPECT_EQ(logger.droppedLogCount(), 0u)
        << "a single message to an idle logger must never be dropped";
}

TEST(AsyncLogger, OneMillionLogCallsAreFullyAccountedForWithNoSilentLoss)
{
    // Invariant regardless of ring saturation:
    //   records_on_disk + records_dropped == total_sent
    //
    // With drop-instead-of-yield semantics, a tight loop of 1M messages will
    // saturate the 4096-record ring.  The test does NOT require zero drops —
    // it requires that every record is either written to disk or counted,
    // and that the producer never blocked or stalled.
    const std::string filePath{ "/tmp/arbitrage_test_1m_calls.log" };
    constexpr uint64_t kMessageCount = 1'000'000u;

    AsyncLogger logger{ filePath };
    logger.start();
    for (uint64_t messageIndex = 0u; messageIndex < kMessageCount; ++messageIndex)
        logger.logInfo("hot_path_event");
    logger.stop();

    const uint64_t linesOnDisk   = static_cast<uint64_t>(countLinesInFile(filePath));
    const uint64_t droppedCount  = logger.droppedLogCount();

    EXPECT_EQ(linesOnDisk + droppedCount, kMessageCount)
        << "every record must be either on disk or counted as dropped — "
           "no silent loss allowed (on_disk=" << linesOnDisk
        << ", dropped=" << droppedCount << ")";
}

TEST(AsyncLogger, ConcurrentProducersPreservePerProducerOrderAndAccountForEveryMessage)
{
    const std::string filePath{ "/tmp/arbitrage_test_concurrent_logging.log" };
    constexpr std::size_t kProducerCount = 3u;
    constexpr int kMessagesPerProducer = 10'000;
    AsyncLogger logger{ filePath };
    logger.start();
    std::barrier startGate{ static_cast<std::ptrdiff_t>(kProducerCount + 1u) };
    std::array<std::thread, kProducerCount> producers;
    for (std::size_t producerIndex = 0u; producerIndex < kProducerCount; ++producerIndex)
    {
        producers[producerIndex] = std::thread([&, producerIndex]()
        {
            startGate.arrive_and_wait();
            for (int messageIndex = 0; messageIndex < kMessagesPerProducer; ++messageIndex)
                logger.logInfoFormatted("producer=%zu sequence=%d", producerIndex, messageIndex);
        });
    }
    startGate.arrive_and_wait();
    for (auto& producer : producers)
        producer.join();
    logger.stop();

    std::array<int, kProducerCount> previousSequence;
    previousSequence.fill(-1);
    std::ifstream input{ filePath };
    std::string line;
    uint64_t records = 0u;
    while (std::getline(input, line))
    {
        const auto marker = line.find("producer=");
        ASSERT_NE(marker, std::string::npos);
        std::size_t producerIndex = kProducerCount;
        int sequence = -1;
        ASSERT_EQ(std::sscanf(line.c_str() + marker, "producer=%zu sequence=%d",
                              &producerIndex, &sequence), 2);
        ASSERT_LT(producerIndex, kProducerCount);
        EXPECT_GT(sequence, previousSequence[producerIndex]);
        EXPECT_LT(sequence, kMessagesPerProducer);
        previousSequence[producerIndex] = sequence;
        ++records;
    }
    EXPECT_EQ(records + logger.droppedLogCount(), kProducerCount * kMessagesPerProducer);
}

TEST(AsyncLogger, ProducerExitPreservesQueuedMessagesAndCapacityOverflowIsCounted)
{
    const std::string filePath{ "/tmp/arbitrage_test_producer_limit.log" };
    AsyncLogger logger{ filePath };
    logger.start();
    for (int producerIndex = 0; producerIndex < 9; ++producerIndex)
    {
        std::thread producer([&]() { logger.logInfo("producer_message"); });
        producer.join();
    }
    logger.stop();
    EXPECT_EQ(countLinesInFile(filePath), 8u);
    EXPECT_EQ(logger.droppedLogCount(), 1u);
}

TEST(AsyncLogger, AlternatingLoggerInstancesReuseTheirProducerRegistrations)
{
    AsyncLogger first{ "/tmp/arbitrage_test_first_logger.log" };
    AsyncLogger second{ "/tmp/arbitrage_test_second_logger.log" };
    first.start();
    second.start();
    for (int messageIndex = 0; messageIndex < 20; ++messageIndex)
    {
        first.logInfo("first");
        second.logInfo("second");
    }
    first.stop();
    second.stop();
    EXPECT_EQ(countLinesInFile("/tmp/arbitrage_test_first_logger.log"), 20u);
    EXPECT_EQ(countLinesInFile("/tmp/arbitrage_test_second_logger.log"), 20u);
    EXPECT_EQ(first.droppedLogCount(), 0u);
    EXPECT_EQ(second.droppedLogCount(), 0u);
}

TEST(AsyncLogger, ReconstructedLoggerDoesNotUseStaleProducerRing)
{
    const std::string filePath{ "/tmp/arbitrage_test_reconstructed_logger.log" };
    std::optional<AsyncLogger> logger;
    for (int instanceIndex = 0; instanceIndex < 3; ++instanceIndex)
    {
        logger.emplace(filePath);
        logger->start();
        logger->logInfo("fresh_instance");
        logger->stop();
        EXPECT_EQ(countLinesInFile(filePath), 1u);
        EXPECT_EQ(logger->droppedLogCount(), 0u);
        logger.reset();
    }
}

TEST(AsyncLogger, LoggingBeforeStartAndAfterStopIsCountedAsDropped)
{
    const std::string filePath{ "/tmp/arbitrage_test_inactive_logger.log" };
    AsyncLogger logger{ filePath };
    logger.logInfo("before_start");
    EXPECT_EQ(logger.droppedLogCount(), 1u);
    logger.start();
    logger.logInfo("active");
    logger.stop();
    logger.logInfo("after_stop");
    logger.logInfoFormatted("after_stop=%d", 42);
    EXPECT_EQ(logger.droppedLogCount(), 3u);
    EXPECT_EQ(countLinesInFile(filePath), 1u);
    EXPECT_TRUE(fileContainsSubstring(filePath, "active"));
}

TEST(AsyncLogger, FatalAfterStopStillReportsMessageAndAborts)
{
    ASSERT_DEATH(
    {
        AsyncLogger logger{ "/tmp/arbitrage_test_stopped_fatal.log" };
        logger.start();
        logger.stop();
        logger.logFatal("fatal_after_stop");
    }, "FATAL AsyncLogger: fatal_after_stop");
}

TEST(AsyncLogger, LogFatalAbortsTheProcess)
{
    // GTest death tests spawn a child process.  The child calls logFatal(),
    // which pushes the record, calls stop() to drain, then calls std::abort().
    // The parent verifies the child terminated abnormally.
    ASSERT_DEATH(
    {
        AsyncLogger logger{ "/tmp/arbitrage_test_fatal.log" };
        logger.start();
        logger.logFatal("unrecoverable_engine_failure");
    }, "");
}
