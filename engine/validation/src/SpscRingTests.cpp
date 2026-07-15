#include <gtest/gtest.h>
#include "harness/inc/SpscRing.hpp"

#include <atomic>
#include <cstdint>
#include <thread>

// SpscRingTests.cpp — validates correctness and ordering of the lock-free ring buffer.

using arbitrage::harness::SpscRing;

// ---------------------------------------------------------------------------
// Construction and initial state
// ---------------------------------------------------------------------------

TEST(SpscRing, IsEmptyOnConstruction)
{
    SpscRing<uint64_t, 1024> ring;
    EXPECT_TRUE(ring.isEmpty());
    EXPECT_FALSE(ring.isFull());
    EXPECT_EQ(ring.approximateOccupiedSlotCount(), 0u);
    EXPECT_EQ(ring.capacity(), 1024u);
}

// ---------------------------------------------------------------------------
// Basic push and pop
// ---------------------------------------------------------------------------

TEST(SpscRing, TryPushIntoEmptyRingSucceeds)
{
    SpscRing<uint64_t, 1024> ring;
    EXPECT_TRUE(ring.tryPush(42ULL));
}

TEST(SpscRing, IsNotEmptyAfterOnePush)
{
    SpscRing<uint64_t, 1024> ring;
    ASSERT_TRUE(ring.tryPush(42ULL));
    EXPECT_FALSE(ring.isEmpty());
    EXPECT_EQ(ring.approximateOccupiedSlotCount(), 1u);
}

TEST(SpscRing, TryPopRecoversPushedValueCorrectly)
{
    SpscRing<uint64_t, 1024> ring;
    ASSERT_TRUE(ring.tryPush(7777ULL));
    uint64_t poppedValue = 0;
    ASSERT_TRUE(ring.tryPop(poppedValue));
    EXPECT_EQ(poppedValue, 7777ULL);
}

TEST(SpscRing, IsEmptyAfterPushAndPop)
{
    SpscRing<uint64_t, 1024> ring;
    ASSERT_TRUE(ring.tryPush(1ULL));
    uint64_t poppedValue = 0;
    ASSERT_TRUE(ring.tryPop(poppedValue));
    EXPECT_TRUE(ring.isEmpty());
}

TEST(SpscRing, TryPopFromEmptyRingReturnsFalse)
{
    SpscRing<uint64_t, 1024> ring;
    uint64_t unusedValue = 0;
    EXPECT_FALSE(ring.tryPop(unusedValue));
}

// ---------------------------------------------------------------------------
// Capacity limits
// ---------------------------------------------------------------------------

TEST(SpscRing, IsFullWhenAllSlotsAreOccupied)
{
    SpscRing<uint64_t, 64> ring;
    for (uint64_t fillIndex = 0; fillIndex < 64; ++fillIndex)
        ASSERT_TRUE(ring.tryPush(fillIndex)) << "Push failed at index " << fillIndex;

    EXPECT_TRUE(ring.isFull());
    EXPECT_EQ(ring.approximateOccupiedSlotCount(), 64u);
}

TEST(SpscRing, TryPushIntoFullRingReturnsFalse)
{
    SpscRing<uint64_t, 64> ring;
    for (uint64_t fillIndex = 0; fillIndex < 64; ++fillIndex)
        ASSERT_TRUE(ring.tryPush(fillIndex));

    EXPECT_FALSE(ring.tryPush(9999ULL))
        << "Push into a full ring should return false";
}

// ---------------------------------------------------------------------------
// Ordering
// ---------------------------------------------------------------------------

TEST(SpscRing, FifoOrderingPreservedAcross64Elements)
{
    SpscRing<uint64_t, 64> ring;
    for (uint64_t pushValue = 0; pushValue < 64; ++pushValue)
        ASSERT_TRUE(ring.tryPush(pushValue));

    for (uint64_t expectedValue = 0; expectedValue < 64; ++expectedValue)
    {
        uint64_t poppedValue = 0;
        ASSERT_TRUE(ring.tryPop(poppedValue));
        EXPECT_EQ(poppedValue, expectedValue)
            << "FIFO ordering violated at position " << expectedValue;
    }
}

// ---------------------------------------------------------------------------
// Compile-time enforcement
// ---------------------------------------------------------------------------

TEST(SpscRing, CapacityIsPowerOfTwo)
{
    // The static_assert in SpscRing already enforces this at compile time.
    // This test documents the design constraint and confirms legal capacities.
    SpscRing<uint64_t, 1>    ring1;    EXPECT_EQ(ring1.capacity(), 1u);
    SpscRing<uint64_t, 2>    ring2;    EXPECT_EQ(ring2.capacity(), 2u);
    SpscRing<uint64_t, 1024> ring1024; EXPECT_EQ(ring1024.capacity(), 1024u);
    SpscRing<uint64_t, 8192> ring8192; EXPECT_EQ(ring8192.capacity(), 8192u);
}

// ---------------------------------------------------------------------------
// Single-threaded round-trip at scale
// ---------------------------------------------------------------------------

TEST(SpscRing, OneMillionSingleThreadedRoundTripsWithZeroMismatches)
{
    constexpr uint64_t kRoundTripCount = 1'000'000;
    SpscRing<uint64_t, 4096> ring;

    uint64_t mismatchCount = 0;
    for (uint64_t roundTripIndex = 0; roundTripIndex < kRoundTripCount; ++roundTripIndex)
    {
        ASSERT_TRUE(ring.tryPush(roundTripIndex));
        uint64_t recovered = 0;
        ASSERT_TRUE(ring.tryPop(recovered));
        if (recovered != roundTripIndex)
            ++mismatchCount;
    }

    EXPECT_EQ(mismatchCount, 0u)
        << mismatchCount << " value mismatches in 1M round-trips";
}

// ---------------------------------------------------------------------------
// Two-threaded producer/consumer — correctness and ordering
// ---------------------------------------------------------------------------

TEST(SpscRing, TenMillionTwoThreadedMessagesArrivedInOrder)
{
    constexpr uint64_t kMessageCount = 10'000'000;
    SpscRing<uint64_t, 8192> ring;

    std::atomic<bool>     orderingViolationDetected{ false };
    std::atomic<uint64_t> receivedMessageCount{ 0 };
    uint64_t              expectedNextValue = 0;

    // Consumer thread: spins until it has received exactly kMessageCount values.
    // Breaking on count (not a stop flag) is race-free because the producer
    // pushes exactly kMessageCount items — the consumer always terminates.
    std::thread consumerThread([&]()
    {
        while (receivedMessageCount.load(std::memory_order_relaxed) < kMessageCount)
        {
            uint64_t receivedValue = 0;
            if (ring.tryPop(receivedValue))
            {
                if (receivedValue != expectedNextValue)
                    orderingViolationDetected.store(true, std::memory_order_relaxed);

                ++expectedNextValue;
                receivedMessageCount.fetch_add(1, std::memory_order_relaxed);
            }
        }
    });

    // Producer: push sequential values; yield when ring is full to avoid
    // starving the consumer on a single core.
    for (uint64_t sentValue = 0; sentValue < kMessageCount; ++sentValue)
    {
        while (!ring.tryPush(sentValue))
            std::this_thread::yield();
    }

    consumerThread.join();

    EXPECT_EQ(receivedMessageCount.load(), kMessageCount)
        << "Not all messages were received";
    EXPECT_FALSE(orderingViolationDetected.load())
        << "FIFO ordering was violated — a value arrived out of sequence";
}
