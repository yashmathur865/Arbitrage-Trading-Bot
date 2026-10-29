#pragma once

// ThreadControl.hpp — platform thread management declarations.
//
// On non-Linux platforms every function compiles and runs as a documented no-op.
// Nothing outside platform/src/ThreadControl.cpp ever touches pthread or sched calls.

#include <string>
#include <string_view>

namespace arbitrage::platform {

// ---------------------------------------------------------------------------
// Result type — returned by every function so the caller can decide whether
// to abort or log and continue. Never throws on the hot path.
// ---------------------------------------------------------------------------
struct ThreadControlResult
{
    bool        succeeded;
    std::string failureReason;   // empty when succeeded == true

    [[nodiscard]] static ThreadControlResult success()
    {
        return ThreadControlResult{ true, {} };
    }

    [[nodiscard]] static ThreadControlResult failure(std::string reason)
    {
        return ThreadControlResult{ false, std::move(reason) };
    }
};

// ---------------------------------------------------------------------------
// Binds the calling thread to exactly one CPU core.
// On non-Linux platforms this is a documented no-op that returns success.
// ---------------------------------------------------------------------------
[[nodiscard]] ThreadControlResult pinCurrentThreadToCore(int coreIndex);

// ---------------------------------------------------------------------------
// Elevates the calling thread to SCHED_FIFO with the given priority level
// (1 = lowest real-time, 99 = highest). Requires CAP_SYS_NICE or root.
// On non-Linux platforms this is a documented no-op.
// ---------------------------------------------------------------------------
[[nodiscard]] ThreadControlResult setCurrentThreadToRealtimePriority(int priorityLevel);

// ---------------------------------------------------------------------------
// Assigns a human-readable name to the calling thread (max 15 chars on Linux).
// On non-Linux platforms this is a documented no-op.
// ---------------------------------------------------------------------------
[[nodiscard]] ThreadControlResult setCurrentThreadName(std::string_view name);

// ---------------------------------------------------------------------------
// Returns the number of logical CPU cores available to this process.
// ---------------------------------------------------------------------------
[[nodiscard]] int getAvailableCoreCount();

// ---------------------------------------------------------------------------
// Reads /proc/thread-self/status to verify the caller's single-core affinity.
// Returns -1 for multiple allowed CPUs, parse failure, or non-Linux platforms.
// Used in validation — not for the hot path.
// ---------------------------------------------------------------------------
[[nodiscard]] int readCurrentThreadCoreAssignment();

}  // namespace arbitrage::platform
