#pragma once

// SpscRing.hpp — Single-Producer / Single-Consumer lock-free ring buffer
//
// The communication primitive for every thread boundary in the engine.
// One thread pushes; one thread pops; no mutex, no kernel, no allocator.
//
// Three hardware tricks live here (documented in Remember/Low_Latency_Tricks.md):
//   1. Power-of-two capacity + bitmask wrap  — eliminates modulo division
//   2. alignas(64) on each index             — prevents false sharing
//   3. Acquire/release memory ordering       — avoids full memory barriers
//
// kCapacity MUST be a power of two — enforced at compile time.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace arbitrage::harness {

template <typename ElementType, std::size_t kCapacity>
class SpscRing
{
    static_assert(kCapacity > 0,
        "SpscRing: kCapacity must be greater than zero");
    static_assert((kCapacity & (kCapacity - 1)) == 0,
        "SpscRing: kCapacity must be a power of two (e.g. 1024, 4096, 8192)");
    static_assert(std::is_trivially_copyable_v<ElementType>,
        "SpscRing: ElementType must be trivially copyable (no heap, no exceptions on copy)");

    // The bitmask replaces every modulo operation with a single AND instruction.
    static constexpr std::size_t kSlotIndexMask = kCapacity - 1;

    // Producer and consumer indices live on separate cache lines.
    // Without this, writing producerIndex_ on one core invalidates the cache
    // line holding consumerIndex_ on the other core — false sharing.
    //alignas - alignment specifier in c++
    alignas(64) std::atomic<std::size_t> producerIndex_{ 0 };
    alignas(64) std::atomic<std::size_t> consumerIndex_{ 0 };

    // The actual storage. Sits between the two indices in memory,
    // not adjacent to either — no false sharing with the hot counters.
    // Zero-initialised: eliminates a GCC false-positive about uninitialized reads
    // when the function is inlined and the empty-guard is not tracked across branches.
    // Cost: one-time at startup — zero on the hot path.
    ElementType slots_[kCapacity]{};

public:
    SpscRing()  = default;
    ~SpscRing() = default;

    // Non-copyable, non-movable — this ring owns its storage.
    SpscRing(const SpscRing&)            = delete;
    SpscRing& operator=(const SpscRing&) = delete;

    // -----------------------------------------------------------------------
    // tryPush — called by the producer thread only.
    //
    // Writes element into the next available slot and advances the producer
    // index. Returns false immediately if the ring is full (non-blocking).
    // The caller must handle backpressure — never spin-wait inside this call.
    // -----------------------------------------------------------------------
    // [[nodiscard]] - C++ Attribute
    [[nodiscard]] bool tryPush(const ElementType& element) noexcept
    {
        const std::size_t currentProducerIndex =
            producerIndex_.load(std::memory_order_relaxed);

        // The ring is full when the producer is exactly kCapacity ahead of
        // the consumer. We read consumerIndex_ with acquire so we see any
        // recent pops before deciding the ring is full.
        const std::size_t currentConsumerIndex =
            consumerIndex_.load(std::memory_order_acquire);

        if (currentProducerIndex - currentConsumerIndex == kCapacity)
            return false;

        // Write the element, then publish the updated index.
        // release ensures the element write is visible before the index advance.
        slots_[currentProducerIndex & kSlotIndexMask] = element;
        producerIndex_.store(currentProducerIndex + 1, std::memory_order_release);

        return true;
    }

    // -----------------------------------------------------------------------
    // tryPop — called by the consumer thread only.
    //
    // Reads the next element from the ring and advances the consumer index.
    // Returns false immediately if the ring is empty (non-blocking).
    // -----------------------------------------------------------------------
    [[nodiscard]] bool tryPop(ElementType& destinationElement) noexcept
    {
        const std::size_t currentConsumerIndex =
            consumerIndex_.load(std::memory_order_relaxed);

        // acquire ensures we see the element written before the producer
        // advanced its index — pairs with the release in tryPush.
        const std::size_t currentProducerIndex =
            producerIndex_.load(std::memory_order_acquire);

        if (currentConsumerIndex == currentProducerIndex)
            return false;

        destinationElement = slots_[currentConsumerIndex & kSlotIndexMask];
        consumerIndex_.store(currentConsumerIndex + 1, std::memory_order_release);

        return true;
    }

    // -----------------------------------------------------------------------
    // Observers — safe to call from either thread for monitoring.
    // All are approximate: by the time you read the result, the other thread
    // may have pushed or popped. Never use these for correctness decisions
    // on the hot path — only for telemetry and validation.
    // -----------------------------------------------------------------------

    [[nodiscard]] bool isEmpty() const noexcept
    {
        return producerIndex_.load(std::memory_order_acquire) ==
               consumerIndex_.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool isFull() const noexcept
    {
        return (producerIndex_.load(std::memory_order_acquire) -
                consumerIndex_.load(std::memory_order_acquire)) == kCapacity;
    }

    [[nodiscard]] std::size_t approximateOccupiedSlotCount() const noexcept
    {
        return producerIndex_.load(std::memory_order_acquire) -
               consumerIndex_.load(std::memory_order_acquire);
    }

    [[nodiscard]] std::size_t capacity() const noexcept
    {
        return kCapacity;
    }
};

}  // namespace arbitrage::harness
