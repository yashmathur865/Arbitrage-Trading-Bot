# Phase 0: Measurement Harness Notes

![Modular Phase 0 harness architecture](https://encrypted-tbn0.gstatic.com/images?q=tbn:ANd9GcSODU4mio88VE9BgTOJ79HGM4mRd-QFxHvFr6x4FwolxOdb5V2EmztDj7k&s=10)

*Modular Phase 0 Harness Architecture. Source attribution provided: Tutisani Consulting.*

Phase 0 supplies thread setup, timing, thread-to-thread queues, latency measurement,
logging, and market-data capture for the C++ engine. Interfaces below refer to the
current code under `engine/platform` and `engine/harness`.

### Sub-Phase 0.1: Thread Control (`engine/platform/inc/ThreadControl.hpp`)

- **Purpose:** Optionally pin the calling thread to a logical CPU and request real-time
  scheduling on Linux. Pinning can reduce migration; `SCHED_FIFO` can reduce scheduling
  delays, but neither eliminates preemption or guarantees a particular latency.
- **Result:** `ThreadControlResult` reports success or a failure reason.
- **Functions:** `pinCurrentThreadToCore(int coreIndex)` calls
  `pthread_setaffinity_np`; `setCurrentThreadToRealtimePriority(int priorityLevel)`
  requests `SCHED_FIFO` via `pthread_setschedparam` (typically requires privileges);
  `setCurrentThreadName(std::string_view)` sets the calling thread's name.
  `getAvailableCoreCount()` and `readCurrentThreadCoreAssignment()` provide diagnostics.
- **Platform behavior:** The Linux implementation is selected by the CMake-provided
  `ARBITRAGE_PLATFORM_LINUX` definition. On other platforms, pinning, priority, and
  naming return success without taking action; core count uses
  `std::thread::hardware_concurrency()`, and assignment returns `-1`.

### Sub-Phase 0.2: CPU Clock Calibration (`engine/harness/inc/CpuClock.hpp`)

- **Purpose:** Measure short intervals in CPU ticks on supported Linux/x86 builds and
  convert them to nanoseconds using a startup calibration.
- **Types:** `CpuTimestamp` holds `uint64_t ticks`; `NanosecondDuration` holds signed
  `int64_t nanoseconds`.
- **Functions:** `readCurrentTimestamp()` uses `__rdtsc()` on Linux and
  `std::chrono::steady_clock` otherwise. `calibrateCpuClock()` compares ticks against
  `CLOCK_MONOTONIC` over a sleep interval on Linux; call it before converting durations.
  `convertToNanoseconds(start, end)` converts the tick difference (or subtracts the
  already-nanosecond timestamps off Linux). `readWallClockNanoseconds()` supplies
  epoch-based timestamps for logs, not interval measurements.
- **Limit:** A TSC tick is not a nanosecond, and a nanosecond-valued result does not
  imply sub-nanosecond measurement accuracy. `rdtsc` is not fully serializing.

### Sub-Phases 0.3 and 0.4: SPSC Ring (`engine/harness/inc/SpscRing.hpp`)

- **Purpose:** Bounded, non-blocking transfer between exactly one producer and one
  consumer without per-item heap allocation or a mutex.
- **Design:** `SpscRing<ElementType, kCapacity>` requires a trivially copyable element
  and a power-of-two capacity. It wraps slot indices using `index & (kCapacity - 1)`;
  the atomic indices have `alignas(64)` separation to reduce false sharing. The
  producer/consumer exchange uses acquire/release memory ordering.
- **Functions:** `tryPush(const ElementType&)` returns `false` when full;
  `tryPop(ElementType&)` returns `false` when empty. `isEmpty()`, `isFull()`,
  `approximateOccupiedSlotCount()`, and `capacity()` are observers. The approximate
  occupancy can change immediately under concurrent use.
- **Constraint:** Multiple producers or consumers violate this ring's SPSC contract.

### Sub-Phase 0.5: Latency Histogram (`engine/harness/inc/LatencyHistogram.hpp`)

- **Purpose:** Store counts rather than every latency sample, then compute approximate
  percentiles (p50, p95, p99, p99.9, p99.99) on a cold path.
- **Design:** Each thread has per-histogram bucket storage. `kBucketCount = 960`:
  16 exact buckets for 0-15 ns and 59 power-of-two bands with 16 sub-buckets each.
  `computeBucketIndex()` uses `std::bit_width` to choose a bucket; percentile results
  return the bucket's lower bound (e.g., 950 ns reports 928 ns).
- **Functions:** `recordSample(NanosecondDuration)` increments the calling thread's
  bucket and total count. First use registers that thread under a mutex; subsequent
  recordings do not acquire it. `percentile(double)` combines registered buckets and
  selects the bucket containing the requested rank. `reset()` requires recording to
  have stopped.
- **Concurrency limitation:** The registry mutex protects the pointer list, but the
  cold reader accesses counters while recording threads write them without atomic
  synchronization. Concurrent percentile reads therefore have a C++ data race;
  `std::atomic_signal_fence` does not fix it. The registry also retains pointers to
  thread-local data, so recording threads must remain alive while it is read.
  Do not describe live concurrent percentiles as thread-safe until this is fixed.

### Sub-Phase 0.6: Latency Probe (`engine/harness/inc/LatencyProbe.hpp`)

- **Purpose:** RAII timer around a scope: construction reads a starting timestamp;
  destruction takes the ending timestamp, converts the duration, and records it into
  a `LatencyHistogram`.
- **Type:** `LatencyProbe` holds a histogram reference and a `CpuTimestamp`; copying
  and moving are disabled. Use it after the clock is calibrated on Linux and after
  the histogram has been prepared for the recording thread.

### Sub-Phase 0.7: Log Record (`engine/harness/inc/LogRecord.hpp`)

- **Purpose:** Fixed-size, trivially copyable log data that can pass through the ring
  without allocating a message string.
- **Type:** `LogRecord` contains an `int64_t` wall-clock timestamp, a `uint8_t`-backed
  `LogSeverity` (`Debug`, `Info`, `Warning`, `Error`, `Fatal`), and `char message[192]`.
  It is typically 208 bytes with the project's ABI; the compile-time check enforces
  only that it fits within 256 bytes.
- **Functions:** `build(severity, text)` copies and terminates a plain message;
  `buildFormatted(severity, format, args...)` uses `std::snprintf` into the fixed buffer.
  Oversize messages are truncated.

### Sub-Phase 0.8: Async Logger (`engine/harness/inc/AsyncLogger.hpp`)

- **Purpose:** Move file writes off the single producer's path. An
  `SpscRing<LogRecord, 4096>` passes records to a dedicated logger thread.
- **Functions:** `start()` opens the file and launches the writer; `stop()` drains,
  joins, flushes, and closes it. `logDebug`, `logInfo`, `logWarning`, and `logError`
  enqueue records. `logInfoFormatted` provides formatted diagnostic messages.
  `droppedLogCount()` tracks records discarded when the ring is full.
  `logFatal()` attempts to enqueue a fatal message, calls `stop()`, then aborts.
- **Constraint:** Logging methods are intended for one producer thread; a full ring
  drops records rather than blocking. Formatted logging is not meant for tight loops.

### Sub-Phase 0.9: Raw Message Record (`engine/harness/inc/RawMessageRecord.hpp`)

- **Purpose:** Fixed-size capture of a received frame for asynchronous recording.
- **Type:** `RawMessageRecord` stores receive ticks, wall-clock nanoseconds, byte
  length, a truncation flag, and `char rawMessageBytes[1024]`. It is trivially copyable;
  the expected size is 1048 bytes on the project's ABI. Bytes are not null-terminated;
  oversized messages are clipped and marked truncated.

### Sub-Phase 0.10: Market Data Recorder and Replay Reader

**Interface:** `engine/harness/inc/MarketDataRecorder.hpp`

- **Purpose:** Capture incoming frames to a binary file on a background thread and
  read those fixed-size records back for offline replay.
- **Recorder:** `MarketDataRecorder` owns an `SpscRing<RawMessageRecord, 8192>` and
  a writer thread. After `start()`, the single producer calls
  `recordMessage(std::string_view)`; a full ring drops and counts messages.
  `recordsWrittenCount()`, `droppedMessageCount()`, and
  `currentRecordingFilePath()` expose recording status. `stop()` drains and closes.
- **Reader:** `MarketDataReplayReader` opens a file; check `isValid()` before
  `readNextRecord(RawMessageRecord&)`. `totalRecordCount()` reports complete records;
  `rewind()` seeks to the beginning. Replay reads are single-threaded.
- **Limit:** A recording with dropped or truncated frames is not a complete capture
  of the original feed; check the counters before treating replay as complete.

### Sub-Phase 0.11: Harness Facade (`engine/harness/Harness.hpp`)

- **Purpose:** Single include for the Phase 0 components and engine-wide lifecycle.
- **Functions:** `initializeHarness(logPath, recordingDirectory)` calibrates the
  clock, opens the files, and starts the logger and recorder. `shutdownHarness()`
  drains and stops them. `getGlobalLogger()` and `getGlobalRecorder()` access the
  initialized components.
- **Histograms:** `globalHistogram(std::string_view)` creates/retrieves a named
  histogram for process-wide use. It is intended for startup; concurrent calls
  for the same name are not supported by its documented contract.