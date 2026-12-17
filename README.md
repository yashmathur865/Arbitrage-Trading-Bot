<div align="center">

<img src="docs/assets/hero.svg" alt="Arbitrage Trading Bot. Animated banner: value circulates USDT to ETH to BTC and back to USDT." width="100%">

<p>
  <img alt="C++20" src="https://img.shields.io/badge/C%2B%2B-20-00599C?style=for-the-badge&logo=cplusplus&logoColor=white">
  <img alt="Python 3" src="https://img.shields.io/badge/Python-3-3776AB?style=for-the-badge&logo=python&logoColor=white">
  <img alt="CMake" src="https://img.shields.io/badge/CMake-3.22%2B-064F8C?style=for-the-badge&logo=cmake&logoColor=white">
  <img alt="Linux, WSL2" src="https://img.shields.io/badge/Linux-WSL2%20%7C%20native-FCC624?style=for-the-badge&logo=linux&logoColor=black">
  <img alt="Binance spot" src="https://img.shields.io/badge/Binance-spot-F0B90B?style=for-the-badge&logo=binance&logoColor=black">
</p>

<p>
  <img alt="516 tests run, 0 failed" src="https://img.shields.io/badge/tests-516%20run%2C%200%20failed-2ea44f?style=flat-square">
  <img alt="ASan and UBSan clean" src="https://img.shields.io/badge/ASan%20%2B%20UBSan-clean-2ea44f?style=flat-square">
  <img alt="Lock-free hot path" src="https://img.shields.io/badge/hot%20path-lock--free-8957e5?style=flat-square">
  <img alt="Integer-only money" src="https://img.shields.io/badge/money-integers%20only-0969da?style=flat-square">
  <img alt="Deterministic replay" src="https://img.shields.io/badge/replay-deterministic-0969da?style=flat-square">
  <img alt="Last commit" src="https://img.shields.io/github/last-commit/yashmathur865/Arbitrage-Trading-Bot?style=flat-square">
</p>

<p><b>A triangular-arbitrage engine for Binance spot, built like an HFT system and measured honestly.</b><br>
Lock-free C++20 hot path &middot; integer-only money &middot; deterministic replay &middot; fail-closed live broker &middot; Python watchdog and dashboard</p>

<p>
  <a href="#overview">Overview</a> &middot;
  <a href="#architecture">Architecture</a> &middot;
  <a href="#performance">Performance</a> &middot;
  <a href="#safety-five-independent-layers">Safety</a> &middot;
  <a href="#testing-and-quality">Testing</a> &middot;
  <a href="#python-control-plane-and-dashboard">Dashboard</a> &middot;
  <a href="#quick-start">Quick start</a> &middot;
  <a href="#reviewers-tour">Reviewer's tour</a>
</p>

</div>

---

## Overview

<img src="docs/assets/kpis.svg" alt="Project at a glance: 27.5K lines of C++20, 516 automated tests, 13 ns ring push and pop at p50, 0.43 microsecond strategy evaluation at p50, hot thread 99.5 percent in user mode, 5 safety layers." width="100%">

**ArbitrageTradingBot** watches three Binance order books (BTC/USDT, ETH/USDT, ETH/BTC) and looks for a round trip through all three that ends with more money than it started with, after fees. When it finds one it executes the three legs, sizes each leg from the previous leg's *actual* fill, and unwinds if anything goes wrong halfway.

It is written the way a low-latency desk would write it: a hot path of lock-free queues and fixed-size structs pinned to dedicated cores, money kept in integers, every latency measured with `rdtsc` and reported as percentiles, and a live broker that fails closed.

> [!NOTE]
> **Honest physics.** Over the public internet the round trip to Binance is 10 to 100 ms, so colocated firms win every real race. On the live feed this engine found **zero** profitable triangles in each of three 120-second runs, which is what you would expect. Profit was never the point. The point is the engineering: a system designed as if every microsecond mattered, with every claim measured and every failure mode handled on purpose.

### What this project demonstrates

| Area | What you will find | Start here |
|---|---|---|
| **Low-latency systems** | Lock-free SPSC rings, cache-line layout, CPU pinning, `rdtsc` timing, a hot loop with no allocation, locks or virtual calls | [SpscRing.hpp](engine/harness/inc/SpscRing.hpp), [HotThread.cpp](engine/core/src/HotThread.cpp) |
| **Numerics** | Integer-only money, `__int128` cross rates with exact scale cancellation, exact decimal parsing that refuses to round | [CrossRateCalculator.cpp](engine/strategy/src/CrossRateCalculator.cpp), [DecimalString.hpp](engine/exchange/inc/DecimalString.hpp) |
| **Networking** | TLS, RFC 6455 WebSocket and HTTPS clients written over OpenSSL; HMAC-SHA256 request signing | [engine/network](engine/network), [BinanceAuthenticator.cpp](engine/broker/src/BinanceAuthenticator.cpp) |
| **Protocols and state machines** | Binance snapshot-plus-diff order-book sync, gap detection, resync; eight-state leg-risk machine with unwind paths | [BinanceBookSynchronizer.hpp](engine/exchange/inc/BinanceBookSynchronizer.hpp), [LegRiskStateMachine.hpp](engine/broker/inc/LegRiskStateMachine.hpp) |
| **Reliability** | Kill switch, exchange-rules guard, safe shutdown with an exit-code contract, out-of-process watchdog with emergency cancel-all | [ExchangeRulesGuard.hpp](engine/exchange/inc/ExchangeRulesGuard.hpp), [engine_watchdog.py](python/watchdog/engine_watchdog.py) |
| **Testing** | 516 GoogleTest cases, ASan + UBSan runs, deterministic replay, real exchange captures as fixtures | [engine/validation](engine/validation) |
| **Python and tooling** | Streamlit and Plotly dashboard, AES-256-GCM credential vault, systemd units | [python](python), [deploy](deploy) |

---

## Triangular arbitrage in 60 seconds

Three markets are tied together by one identity: **ETH/BTC &asymp; ETH/USDT &divide; BTC/USDT**. When the quoted prices drift out of line, a loop through all three ends with more money than it started with. Binance charges a 0.10% taker fee per leg, so the loop has to beat **0.30%** before it earns anything.

| | Leg 1 | Leg 2 | Leg 3 | Profit multiplier |
|---|---|---|---|---|
| **Direction A**<br>USDT &rarr; ETH &rarr; BTC &rarr; USDT | buy ETH/USDT at the ask | sell ETH/BTC at the bid | sell BTC/USDT at the bid | `(ETHBTC bid × BTCUSDT bid) / ETHUSDT ask` |
| **Direction B**<br>BTC &rarr; ETH &rarr; USDT &rarr; BTC | buy ETH/BTC at the ask | sell ETH/USDT at the bid | buy BTC/USDT at the ask | `ETHUSDT bid / (ETHBTC ask × BTCUSDT ask)` |

$$
\text{trade only if}\quad \text{multiplier} \;\ge\; 1 + 3 \times 0.0010 \;=\; 1.003
$$

<details>
<summary><b>Worked example</b> (deliberately exaggerated prices)</summary>

&nbsp;

With ETH/USDT ask = 3000, ETH/BTC bid = 0.0500 and BTC/USDT bid = 61000 (Direction A):

1. 1 USDT buys 1/3000 ETH.
2. That ETH sells for 0.05/3000 BTC.
3. That BTC sells for 0.05 × 61000 / 3000 &asymp; **1.0167 USDT**.

Gross edge 1.67%, minus 0.30% of fees &asymp; **137 basis points** net. On real markets the edge is almost always far below 0.30%, so the answer is nearly always "no trade". Sizing is depth-aware: the notional is the smallest of the three legs' best-level capacities, capped at $100.

</details>

**Why it is hard:** the three legs are not atomic. Leg 2 can be rejected, leg 3 can partially fill, the exchange's rules can change underneath you, and the book you are reading may be stale. Most of this codebase exists to handle those cases deliberately.

---

## Architecture

<img src="docs/assets/architecture.svg" alt="System architecture. Binance market data enters the I/O thread, crosses a lock-free ring to the hot thread, signals cross a second ring to the order thread, which talks to Binance. Support threads and a Python control plane sit alongside." width="100%">

**Design principles**

- **Hot path and cold path are split.** The hot path is 100% C++. Python never touches a market tick or an order; it configures, supervises and displays.
- **Threads exist only at I/O boundaries**, joined by single-producer/single-consumer rings. Parse, book, strategy and risk are source-code layers, but at runtime they are one synchronous call chain on one pinned thread.
- **The steady-state per-tick path does not allocate, lock, or enter the kernel.** The book and strategy modules contain no heap allocation, mutex or virtual call, and the measured hot thread spends 99.5% of its CPU time in user mode ([see below](#performance)).
- **The strategy is a pure function of a snapshot.** Same input, same output, which is what makes deterministic replay possible.

<details>
<summary><b>Thread map</b> (default 8-logical-core plan: one physical core per pinned thread, hyper-thread siblings left idle)</summary>

&nbsp;

| Thread | Core | Role | Waits by |
|---|---|---|---|
| **Market-data I/O** | 2 | Owns the TLS WebSocket; records the raw frame, parses, sequence-checks, pushes to the ring | blocking socket read |
| **Hot** | 4 (real-time priority 1 when permitted) | Pops a depth update, applies it to the books, snapshots the top of book, evaluates the strategy, queues a signal | busy-poll (`_mm_pause`) |
| **Order I/O** | 6 | Runs the three-leg state machine, signs and sends orders, applies rate and risk limits | busy-poll, blocks during network calls |
| Engine control | 0 | Starts the pipeline, then idles | 100 ms sleeps |
| Logger, Recorder | unpinned | Drain per-producer rings to the log file and the raw `.bin` recording | sleep 100 &micro;s when idle |
| Telemetry writer | unpinned | Writes the JSON status file once per second (atomic rename) | 1 s sleep |
| Listen-key keep-alive, User-data stream | unpinned | Private fill notifications | socket / 10 s sleeps |

Rings: depth updates (4096 slots), trade signals (16), attempt results (16), plus one log ring per producer.

</details>

### Life of one tick

```mermaid
sequenceDiagram
    autonumber
    participant B as Binance
    participant IO as I/O thread (core 2)
    participant R1 as SPSC ring
    participant H as Hot thread (core 4)
    participant R2 as Signal ring
    participant O as Order thread (core 6)

    B->>IO: depth diff frame (every 100 ms, per symbol)
    IO->>IO: stamp rdtsc, tee the raw bytes to the recorder
    IO->>IO: simdjson parse, decimal string to int64 ticks
    IO->>IO: sequence check (U, u) in the synchronizer
    IO->>R1: tryPush(DepthUpdate)
    R1-->>H: tryPop(DepthUpdate)
    H->>H: apply the delta to a flat-array book
    H->>H: top-of-book snapshot of all 3 symbols
    H->>H: evaluate(): is ratio at least 1.003 ?
    alt profitable and all books synchronized
        H->>R2: attempt trade (kill switch and rate gates)
        R2-->>O: pop signal
        O->>B: leg 1, signed market order
        B-->>O: fill
        O->>B: leg 2, sized from the real fill
        B-->>O: fill
        O->>B: leg 3, sized from the real fill
        B-->>O: fill
        O-->>H: attempt result (PnL, residual inventory)
    else no edge (almost every tick)
        H->>H: wait for the next update
    end
```

---

## Engineering highlights

<table>
<tr>
<td width="50%" valign="top">

**Lock-free rings between threads**<br>
Single-producer/single-consumer queue: a power-of-two mask instead of modulo, producer and consumer indices on separate 64-byte cache lines, acquire/release ordering instead of full fences. Non-blocking by contract: full or empty is reported, never waited on.<br>
<sub><a href="engine/harness/inc/SpscRing.hpp">SpscRing.hpp</a></sub>

</td>
<td width="50%" valign="top">

**Money is integers**<br>
Prices and quantities are `int64` ticks and lots. Decimal strings are parsed exactly and *rejected*, never rounded, when they carry more digits than the active scale. Cross rates use `__int128` with the price scales cancelling exactly, so no floating point goes near an order.<br>
<sub><a href="engine/exchange/inc/DecimalString.hpp">DecimalString.hpp</a> &middot; <a href="engine/strategy/src/CrossRateCalculator.cpp">CrossRateCalculator.cpp</a></sub>

</td>
</tr>
<tr>
<td width="50%" valign="top">

**Order books and the Binance sync protocol**<br>
Flat-array books (top 20 levels per side), not `std::map`. Snapshot-plus-diff splice with a six-state machine. Any sequence gap, ring overflow, over-capacity frame or precision loss invalidates the books and re-seeds them; the strategy refuses to evaluate until all three are synchronised.<br>
<sub><a href="engine/book/src/OrderBook.cpp">OrderBook.cpp</a> &middot; <a href="engine/core/src/DepthIngest.cpp">DepthIngest.cpp</a></sub>

</td>
<td width="50%" valign="top">

**Measure everything, trust percentiles**<br>
`rdtsc` timestamps at every boundary, calibrated at startup. HDR-style histograms with single-writer slots (no atomic read-modify-write on record) and an RAII `LatencyProbe`. Averages hide tails, so p99 and p99.9 are first-class.<br>
<sub><a href="engine/harness/inc/LatencyHistogram.hpp">LatencyHistogram.hpp</a> &middot; <a href="engine/harness/inc/CpuClock.hpp">CpuClock.hpp</a></sub>

</td>
</tr>
<tr>
<td width="50%" valign="top">

**A simulator that refuses to lie**<br>
"Instant fill at the price you saw" is the classic backtest lie. Here a signal fills N frames later against the book *as it is then*, with per-leg fees, missed fills and drawdown tracking. Replays are deterministic: two runs produce identical book checksums.<br>
<sub><a href="engine/simulation/src/FillSimulator.cpp">FillSimulator.cpp</a> &middot; <a href="engine/replay/src/ReplayEngine.cpp">ReplayEngine.cpp</a></sub>

</td>
<td width="50%" valign="top">

**Leg risk handled explicitly**<br>
Three orders are not atomic. An eight-state machine sizes each leg from the previous leg's real fill, unwinds on a partial failure, and aborts to a human only when the unwind itself fails. Invariant: inventory is zero in every state except `Aborted`.<br>
<sub><a href="engine/broker/src/LegRiskStateMachine.cpp">LegRiskStateMachine.cpp</a></sub>

</td>
</tr>
<tr>
<td width="50%" valign="top">

**Fail-closed against the exchange changing**<br>
Tick sizes, lot sizes and notional limits come from live `exchangeInfo`, are fingerprinted and re-verified every minute. If they change, the engine stops taking new trades, drains in-flight work, cancels, and exits with a code the watchdog understands.<br>
<sub><a href="engine/exchange/inc/ExchangeRulesGuard.hpp">ExchangeRulesGuard.hpp</a></sub>

</td>
<td width="50%" valign="top">

**Network stack written from scratch**<br>
TLS over OpenSSL, an RFC 6455 WebSocket client, and an HTTPS client with chunked decoding and timeouts. The only third-party dependencies are OpenSSL, simdjson and GoogleTest; there is no Boost and no libcurl.<br>
<sub><a href="engine/network">engine/network</a></sub>

</td>
</tr>
</table>

<details>
<summary><b>Deep dive: the lock-free ring</b> (abridged from <code>SpscRing.hpp</code>)</summary>

&nbsp;

```cpp
template <typename ElementType, std::size_t kCapacity>
class SpscRing
{
    static_assert((kCapacity & (kCapacity - 1)) == 0, "kCapacity must be a power of two");
    static_assert(std::is_trivially_copyable_v<ElementType>);

    alignas(64) std::atomic<std::size_t> producerIndex_{ 0 };   // each index owns a cache line:
    alignas(64) std::atomic<std::size_t> consumerIndex_{ 0 };   // no false sharing between cores
    ElementType slots_[kCapacity]{};

public:
    [[nodiscard]] bool tryPush(const ElementType& element) noexcept
    {
        const std::size_t head = producerIndex_.load(std::memory_order_relaxed);
        const std::size_t tail = consumerIndex_.load(std::memory_order_acquire);
        if (head - tail == kCapacity)
            return false;                                           // full: report it, never block

        slots_[head & (kCapacity - 1)] = element;                   // mask, not modulo
        producerIndex_.store(head + 1, std::memory_order_release);  // publish after the write
        return true;
    }

    [[nodiscard]] bool tryPop(ElementType& out) noexcept
    {
        const std::size_t tail = consumerIndex_.load(std::memory_order_relaxed);
        const std::size_t head = producerIndex_.load(std::memory_order_acquire);
        if (tail == head)
            return false;                                           // empty: report it, never block

        out = slots_[tail & (kCapacity - 1)];
        consumerIndex_.store(tail + 1, std::memory_order_release);
        return true;
    }
};
```

Why each choice matters: the mask replaces a 20-40 cycle division with one AND; separate cache lines stop the two cores invalidating each other's index; acquire/release gives exactly the ordering a queue needs without a full memory fence.

</details>

<details>
<summary><b>Deep dive: the hot loop</b> (abridged from <code>HotThread.cpp</code>; timing and counters omitted)</summary>

&nbsp;

```cpp
void HotThread::hotThreadLoop() noexcept
{
    DepthUpdate update{};
    while (!stopRequested_.load(std::memory_order_relaxed))
    {
        if (broker_ != nullptr)
            broker_->processCompletedAttempts();                    // results from the order thread

        if (hotRing_.tryPop(update))
        {
            book_.applyDepthUpdate(update);                         // flat arrays, no allocation
            latestSnapshot_ = captureFromBook(book_);               // best bid/ask of all 3 symbols
            const auto opportunity = strategyEngine_.evaluate(latestSnapshot_);   // pure function
            if (opportunity.isProfitable() && broker_ != nullptr)
                static_cast<void>(broker_->attemptTrade(opportunity, latestSnapshot_));
        }
        else
            _mm_pause();                                            // spin: no sleep, no syscall
    }
}
```

</details>

<details>
<summary><b>Deep dive: exact triangle math with <code>__int128</code></b> (from <code>CrossRateCalculator.cpp</code>)</summary>

&nbsp;

Direction A, in ticks. With `U` the USDT price scale shared by BTCUSDT and ETHUSDT and `Q` the ETHBTC price scale, the USDT scale cancels exactly, and `kCrossRatePrecision / Q` is an exact integer because `Q` is a power of ten:

```cpp
// ratio_A * 1e9 = ethBtcBid * btcUsdtBid * (1e9 / Q) / ethUsdtAsk       (U cancels exactly)
const __int128 numerator =
    static_cast<__int128>(snapshot.ethBtcBestBidPriceTicks) *
    snapshot.btcUsdtBestBidPriceTicks *
    (kCrossRatePrecision / ethBtcPriceScale);

return divideRatio(numerator, snapshot.ethUsdtBestAskPriceTicks);
```

The profitability test is then one integer comparison, `ratio >= kMinimumProfitableRatio` (`1'003'000'000`), with `static_assert`s guarding the constants against overflow. `StrategyEngine::evaluate()` tries Direction A first and returns early, because both directions cannot be profitable at once without ETHBTC's bid exceeding its ask.

</details>

<details>
<summary><b>Deep dive: order-book synchronisation</b> (Binance snapshot-plus-diff protocol)</summary>

&nbsp;

```mermaid
stateDiagram-v2
    direction LR
    [*] --> Connecting
    Connecting --> Buffering: socket up
    Buffering --> Synchronized: snapshot splices
    Buffering --> SnapshotStale: no splice point
    SnapshotStale --> Buffering: re-fetch snapshot
    Synchronized --> GapDetected: U is not last u + 1
    GapDetected --> Reconnecting: invalidate books
    Reconnecting --> Connecting: back off
```

Diffs are buffered while a REST snapshot (`lastUpdateId = S`) is fetched; diffs with `u < S` are dropped, the first diff must satisfy `U <= S + 1 <= u`, and every later diff must start exactly one past the previous `u`. The snapshot levels seed the book, and books are invalidated on every reconnect, gap or ring overflow, so a stale book can never reach the strategy.

</details>

<details>
<summary><b>Deep dive: three-leg execution and unwind</b></summary>

&nbsp;

```mermaid
stateDiagram-v2
    direction LR
    [*] --> Idle
    Idle --> Leg1Pending: attempt
    Leg1Pending --> Leg2Pending: leg 1 filled
    Leg1Pending --> Idle: rejected (nothing at risk)
    Leg2Pending --> Leg3Pending: leg 2 filled
    Leg2Pending --> Unwinding: rejected or partial
    Leg3Pending --> Complete: leg 3 filled
    Leg3Pending --> Unwinding: leg 3 failed
    Unwinding --> UnwindComplete: unwind filled
    Unwinding --> Aborted: unwind failed
    Complete --> Idle: reset
    UnwindComplete --> Idle: reset
    Aborted --> [*]: needs a human
```

| | Leg 1 | Leg 2 | Leg 3 |
|---|---|---|---|
| **Direction A** | buy ETH/USDT, quantity from the notional | sell ETH/BTC, the exact ETH bought in leg 1 | sell BTC/USDT, the exact BTC received in leg 2 |
| **Direction B** | buy ETH/BTC, quantity from the notional | sell ETH/USDT, the exact ETH bought in leg 1 | buy BTC/USDT, sized from the USDT received minus a 0.1% safety margin |

All legs are market orders. Later legs are sized from the *real* fill of the previous leg, not from the estimate. `Aborted` refuses new attempts until a human resets it, and writes an alert record the watchdog acts on.

</details>

<details>
<summary><b>Deep dive: exchange-rules guard and safe shutdown</b></summary>

&nbsp;

```mermaid
flowchart LR
    S["Startup<br/>fetch exchangeInfo"] --> V{"verified?"}
    V -- "unavailable" --> X76["exit 76<br/>back off, retry"]
    V -- "unsupported" --> X78["exit 78<br/>halt, human needed"]
    V -- "yes" --> G(["gate OPEN<br/>trading allowed"])
    G --> M["monitor thread<br/>re-fetch every 60 s<br/>compare fingerprint"]
    M -- "unchanged" --> G
    M -- "rules changed (2 fetches agree)<br/>symbol halted, precision loss<br/>repeated -1013 rejects<br/>unverifiable for 5 min" --> T["TRIP<br/>gate closes for<br/>new attempts"]
    T --> D["drain in-flight<br/>cancel all<br/>write event file"]
    D --> X75["exit 75<br/>(or 76 / 78)"]
    X75 --> W["watchdog restarts<br/>the engine with<br/>fresh rules"]

    classDef ok fill:#064e3b,stroke:#34d399,color:#ecfdf5
    classDef bad fill:#7f1d1d,stroke:#fb7185,color:#fff1f2
    classDef warn fill:#78350f,stroke:#fbbf24,color:#fffbeb
    class G ok
    class T,X76,X78 bad
    class X75,W warn
```

| Exit code | Meaning | Watchdog action |
|---|---|---|
| `75` | rules changed; engine drained and stopped | restart immediately to re-fetch and re-derive everything |
| `76` | rules could not be verified | back off (30, 60, 120, 300 s) and retry |
| `78` | rules cannot be represented or traded | halt; a human must act |

A tripped guard never un-trips: recovery is a restart. Nothing is hot-swapped.

</details>

<details>
<summary><b>Engineering stories: measured, not guessed</b></summary>

&nbsp;

- **Frame sizes came from data.** A live capture (45 s, about 13k levels) showed single depth events carrying up to 73 (BTCUSDT) and 76 (ETHUSDT) changed levels per side, with more than 20 levels in 2-5% of events. The original 20-level cap would have overflowed under normal conditions, so the element capacity became 128. The cost was measured too: ring push and pop rose from about 50 ns to about 300 ns, acceptable at roughly 10 updates per second per symbol.
- **A scale bug that would have stranded BTC.** ETHBTC `cummulativeQuoteQty` (a BTC amount) was parsed at the wrong scale, so leg 3 computed zero lots for small fills, the unwind failed and BTC was left stranded. Fill amounts are now parsed exactly (BTC at 1e-8) and rounded in the safe direction: spent rounds up, received rounds down.
- **Binance pads decimals.** Real `exchangeInfo` returns `"0.01000000"`-style strings, so deriving a scale by counting digits gives 10^8 instead of 10^2. Scales are now derived from significant digits, and real mainnet and testnet captures are committed as test fixtures. The rules fingerprint deliberately excludes `serverTime` and `MARKET_LOT_SIZE.maxQty`, which drift every few minutes.

</details>

---

## Performance

<img src="docs/assets/latency.svg" alt="Log-scale chart of p50 and p99 latency per stage: empty probe 13 ns, SPSC push and pop 13 ns, strategy evaluate 432 ns, book apply 1.02 microseconds." width="100%">

<img src="docs/assets/threads.svg" alt="Stacked bars of user-mode versus kernel-mode CPU time per thread. The hot thread is 99.5 percent user mode with one voluntary context switch; the logger and recorder threads are about 75 percent kernel mode." width="100%">

**How to read this**

- **The ring is at the measurement floor.** Push plus pop has p50 13 ns, identical to an *empty* probe (two `rdtsc` reads), so the queue costs less than the stopwatch.
- **Strategy evaluation is sub-microsecond.** Fixed-point triangle math in `__int128`: p50 0.43 &micro;s and p99 1.9 &micro;s (medians of three live runs).
- **The hot thread stays in user space.** Sampled after about 100 s of live data, it had used 104.3 s of user CPU and 0.5 s of kernel CPU (99.5% user mode) with **1 voluntary context switch**. The threads that touch the disk and the network (logger, recorder, I/O) carry the system calls, exactly as designed.
- **Tails are honest, not hidden.** The machine is a laptop under WSL2 with no core isolation or real-time priority; the hot thread was preempted by the OS 291 times in those 100 s, which is consistent with the p99.9 spikes. Expect tighter tails on tuned bare metal.
- **The network is the real bottleneck.** A round trip to Binance is 10-100 ms. Everything above is compute.

<details>
<summary><b>Full measurements, all runs</b> (Intel Core i5-1135G7 @ 2.40 GHz, 4 cores / 8 threads, WSL2 Ubuntu 24.04, g++ 13.3 <code>-O3 -march=native</code> + LTO)</summary>

&nbsp;

**Offline** (`harness_validation`, no network)

| Measurement | Samples | p50 | p95 | p99 | p99.9 | p99.99 |
|---|---|---|---|---|---|---|
| SPSC ring push + pop (single thread) | 1,000,000 | 13 ns | 19 ns | 21 ns | 26 ns | 8,192 ns |
| Empty `LatencyProbe` (measurement floor) | 100,000 | 13 ns | n/a | 18 ns | 20 ns | n/a |

The same run proves accounting: 1,000 logger calls with 0 dropped, and recorder `written + dropped == sent` even when the ring is saturated at full CPU speed, plus a byte-for-byte replay check of 40,414 recorded records.

**Live Binance public feed** (`strategy_validation`, 120 s each, read-only, no credentials)

| Run | Strategy evaluate p50 / p99 / p99.9 | Book apply p50 / p99 / p99.9 | I/O arrival to hot-thread pop, p50 / p99 | Frames | Sequence gaps | Ring drops | Opportunities |
|---|---|---|---|---|---|---|---|
| 1 | 672 ns / 1.92 &micro;s / 73.7 &micro;s | 1.02 &micro;s / 11.3 &micro;s / 86.0 &micro;s | 11.3 &micro;s / 6.0 ms | 2,521 | 0 | 0 | 0 |
| 2 | 432 ns / 1.47 &micro;s / 27.6 &micro;s | 0.99 &micro;s / 23.6 &micro;s / 102.4 &micro;s | 18.4 &micro;s / 1.05 ms | 2,147 | 0 | 0 | 0 |
| 3 | 304 ns / 1.92 &micro;s / 65.5 &micro;s | 1.09 &micro;s / 29.7 &micro;s / 147.5 &micro;s | 41.0 &micro;s / 16.8 ms | 1,933 | 0 | 0 | 0 |

Book-apply and arrival-to-pop tails include snapshot re-seeds after resyncs (see [Known limits](#known-limits)) and WSL2 scheduling jitter, so the charts above use p50 for those stages. Strategy evaluation is a pure function and is unaffected.

**Per-thread CPU accounting** (run 3, sampled from `/proc/PID/task/TID` after 100 s)

| Thread | User CPU | Kernel CPU | Voluntary context switches |
|---|---|---|---|
| Hot (core 4) | 104.28 s | 0.49 s | 1 |
| Market-data I/O (core 2) | 7.33 s | 1.88 s | 1,464 |
| Logger / recorder (each of two) | about 2.5 s | about 7.5 s | about 493,000 |

CPU times come from tick-based `/proc` accounting, which under WSL2 can overshoot wall-clock time by a few percent; the user/kernel split is what matters.

**Offline replay** (`simulation_validation` over a recording from run 2): 1,754 frames replayed in about 5 ms, two runs with identical results and identical book checksums.

**Exchange-rules guard against the real exchange** (`rules_guard_validation`): live rules verified, the precision table derived and installed, no trip on unchanged rules, a simulated rule change detected in 3.05 s (the validation polls every 500 ms and allows 5 s; the production default is every 60 s), in-flight work drained, event file written, exit code 75.

**Reproduce**

```bash
./build/harness_validation        # offline
./build/strategy_validation       # 120 s on Binance's public feed
./build/simulation_validation     # replays the newest /tmp/market_data_*.bin
./build/rules_guard_validation    # real exchangeInfo, simulated rule change
```

</details>

---

## Safety: five independent layers

No single check is trusted to be enough. Each layer assumes the ones before it can fail.

| # | Layer | What it protects against | Where |
|---|---|---|---|
| **1** | **Data-integrity gate** | Trading on a stale or partial book: the strategy refuses to evaluate unless all three books are synchronised; gaps, ring overflow, over-capacity frames and precision loss all invalidate and re-seed | [IoThread.cpp](engine/core/src/IoThread.cpp), [DepthIngest.cpp](engine/core/src/DepthIngest.cpp) |
| **2** | **Fail-closed order validation** | Sending an order the exchange will reject or mis-size: every order is checked against step, min/max quantity and min notional derived from *verified live rules*; with no verified rules, nothing is sent | [OrderQuantityValidator.hpp](engine/broker/inc/OrderQuantityValidator.hpp) |
| **3** | **Exchange-rules guard** | The exchange changing tick size, lot size or symbol status mid-run: fingerprint, confirm with a second fetch, close the gate, drain, cancel, exit `75/76/78` | [ExchangeRulesGuard.hpp](engine/exchange/inc/ExchangeRulesGuard.hpp), [GuardedShutdown.cpp](engine/core/src/GuardedShutdown.cpp) |
| **4** | **In-engine risk controls** | Runaway exposure: kill switch on ETH/BTC inventory and drawdown limits, trades-per-minute gate, sliding-window rate limiter (10/s, 100/10 s, 200/day), $100 notional cap, orphaned-order cancel at startup, three-leg state machine with unwind | [KillSwitch.cpp](engine/broker/src/KillSwitch.cpp), [RateLimiter.cpp](engine/broker/src/RateLimiter.cpp), [StartupSafety.cpp](engine/broker/src/StartupSafety.cpp) |
| **5** | **Out-of-process watchdog** | The engine process itself failing: crash detection with an emergency cancel-all and restart (budget of 5 per hour), the exit-code policy, aborted-position alerts and a heartbeat monitor. Cancel-all runs through the watchdog's own REST client, so it works even when the engine is gone | [engine_watchdog.py](python/watchdog/engine_watchdog.py), [binance_rest_cancel.py](python/watchdog/binance_rest_cancel.py) |

Live trading is opt-in at every level: the engine defaults to the Binance **testnet** and refuses mainnet unless the credentials file says `useTestnet: false` **and** `ARBITRAGE_ALLOW_MAINNET=1` is set.

---

## Testing and quality

<img src="docs/assets/tests.svg" alt="Bar chart of 516 GoogleTest tests by area, plus a composition strip: 15.7K lines of C++ engine, 11.8K lines of C++ tests and validation, 2.9K lines of Python." width="100%">

- **516 GoogleTest cases in 77 suites, 0 failures** (515 pass; 1 skips itself when the process lacks `CAP_SYS_NICE`). Run `./build.sh test`.
- **The same suite under AddressSanitizer and UndefinedBehaviorSanitizer is clean.** Run `./build.sh san`.
- **26 Python tests** cover the watchdog's exit-code policy, backoff schedule and rules-event handling.
- **Real data in the tests.** Genuine mainnet and testnet `exchangeInfo` captures, including one taken about 15 hours later, are committed as fixtures ([engine/validation/fixtures](engine/validation/fixtures)).
- **Deterministic replay as a test oracle.** Identical recordings must produce identical book checksums.
- **Validation binaries run each phase against reality**: live public feed, real `exchangeInfo`, and (with keys) the Binance testnet through `broker_integration_tests` and `websocket_integration_tests`, which skip themselves when no credentials are present.
- **Strict compilation.** `-Wall -Wextra -Wpedantic -Wconversion -Wshadow`; the engine builds with `-fno-exceptions -fno-rtti`, and Release builds use `-O3 -march=native` with link-time optimisation.

---

## Python control plane and dashboard

<div align="center">
<img src="docs/assets/dashboard.png" alt="Streamlit monitoring dashboard in a browser window: live prices, P&amp;L chart, trade counters, execution metrics and risk status." width="100%">
<br>
<sub>The real Streamlit app, fed by a demo telemetry generator: <b>live Binance prices, synthetic trading results</b>.</sub>
</div>

<br>

| Component | What it does |
|---|---|
| **Watchdog** ([engine_watchdog.py](python/watchdog/engine_watchdog.py)) | Launches and supervises the engine; crash and aborted-position handling with emergency cancel-all; heartbeat monitor; restart budget; honours exit codes 75, 76 and 78 |
| **Emergency cancel-all** ([binance_rest_cancel.py](python/watchdog/binance_rest_cancel.py)) | Standard-library-only signed REST client that does not depend on the engine and can use separate credentials |
| **Credential vault** ([key_manager.py](python/config/key_manager.py)) | AES-256-GCM with a key derived by PBKDF2-HMAC-SHA256 (480,000 iterations); owner-only file permissions; stored in `~/.arbitrage/`, outside the repository |
| **Config builder** ([config_builder.py](python/config/config_builder.py)) | Interactive CLI that encrypts keys and writes the engine configuration once, at startup |
| **Dashboard** ([streamlit_app.py](python/dashboard/streamlit_app.py)) | Streamlit + Plotly: overview, market data, execution quality, post-trade; a lighter Flask variant is included |
| **Alerts** ([alert_manager.py](python/alerts/alert_manager.py)) | Console, Telegram and e-mail with de-duplication |
| **Analysis** ([replay_compare.py](python/analysis/replay_compare.py)) | Compares live results with the simulator's prediction for the same session |

The engine and Python talk only through small files in `/tmp`: a heartbeat, an atomically replaced telemetry JSON, an aborted-position alert and a rules event going out, and the configuration Python writes once, before startup, coming in. Nothing is ever pushed into a running engine. `deploy/` ships `systemd` units for the watchdog and the dashboard.

---

## Project timeline

```mermaid
timeline
    title Ten phases, 36 commits, July to November 2026
    section July
        Phase 0 - Harness : rdtsc clock : HDR latency histograms : lock-free ring : async logger and recorder
        Phase 1 - Ingest : TLS and WebSocket from scratch : simdjson depth parser : book sync protocol
        Phase 2 - Book engine : flat-array books : replay with checksums
    section August
        Phase 3 - Strategy : fixed-point triangle math : depth-aware sizing
        Phase 4 - Honest simulator : latency-aware fills : PnL and drawdown
        Phases 5 to 7 - Live broker : signed orders : leg-risk state machine : kill switch : WebSocket execution
    section October and November
        Phase 8 - Python control plane : watchdog : dashboard : encrypted credentials
        Phase 9 - Exchange-rules guard : runtime precision : depth integrity : safe shutdown
```

---

## Quick start

> [!WARNING]
> Educational engineering project, not investment advice. It defaults to the Binance testnet; mainnet needs `useTestnet: false` in the credentials file **and** `ARBITRAGE_ALLOW_MAINNET=1`. Orders are capped at $100 notional.

**Prerequisites:** Linux or WSL2 (Ubuntu 22.04+), a C++20 compiler (developed with GCC 13), CMake 3.22+, OpenSSL headers. The first configure downloads GoogleTest and simdjson.

```bash
sudo apt update && sudo apt install -y build-essential cmake git libssl-dev python3-venv

git clone https://github.com/yashmathur865/Arbitrage-Trading-Bot.git
cd Arbitrage-Trading-Bot

./build.sh test        # configure, build every target, run all tests through ctest
./build.sh san         # build and run the ASan + UBSan variant
```

For a faster first look, build only the tests: `cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --target engine_tests --parallel && ./build/engine_tests`.

**What each binary proves**

| Binary | What it demonstrates | Network |
|---|---|---|
| `engine_tests` | 516 unit tests | optional (live TLS tests skip without it) |
| `harness_validation` | Clock calibration, ring and histogram latency, logger and recorder accounting | no |
| `strategy_validation` | 120 s on the live public feed: ingest, books, strategy latency | public data only |
| `simulation_validation` | Honest simulator and determinism over a recording | no |
| `rules_guard_validation` | Exchange-rules guard against the real `exchangeInfo` with a simulated rule change | public endpoint |
| `live_validation` | The whole engine with the live broker (testnet by default); this is what the watchdog launches | API keys |
| `broker_integration_tests`, `websocket_integration_tests` | Signed REST and WebSocket-API order flow | testnet keys |

**Run the full system on the testnet**

```bash
bash deploy/setup.sh                                          # venv, credential directory, IPC files, builds live_validation
python python/config/config_builder.py                        # encrypt testnet keys, write the engine config
./build/live_validation /tmp/binance_testnet_config.json 300  # the engine on the testnet for 300 s
streamlit run python/dashboard/streamlit_app.py               # http://localhost:8501
```

`python python/watchdog/engine_watchdog.py` supervises the same binary (restart budget, exit-code policy, emergency cancel-all); read the heartbeat note under [Known limits](#known-limits) first.

---

## Repository map

```text
.
├── CMakeLists.txt        every target; warnings, LTO, sanitizers
├── build.sh              build | clean | test | san
├── PROJECT_MAP.md        every file, in the order to read it
├── engine/               C++20: 15.7K lines of engine, 11.8K lines of tests and validation
│   ├── platform/         CPU pinning, thread names, real-time priority
│   ├── harness/   1.8K   SPSC ring, rdtsc clock, HDR histograms, async logger, recorder
│   ├── network/   1.4K   TLS, RFC 6455 WebSocket, HTTPS client (OpenSSL only)
│   ├── exchange/  3.0K   Binance types, exact decimals, depth parser, book sync, rules guard
│   ├── book/      0.6K   flat-array order books, cross-rate snapshot, checksums
│   ├── core/      1.8K   I/O thread, hot thread, engine wiring, guarded shutdown
│   ├── strategy/  0.6K   fee model, cross-rate math, depth-aware sizing
│   ├── replay/ simulation/   deterministic replay and the honest fill simulator
│   ├── broker/    4.6K   signing, rate limiter, kill switch, leg state machine, order I/O
│   ├── config/ telemetry/    JSON config in, JSON status out
│   └── validation/       516 tests, validation binaries, real exchange fixtures
├── python/               control plane: 2.9K lines
│   ├── watchdog/         supervisor, heartbeat monitor, emergency cancel-all
│   ├── dashboard/        Streamlit app (4 pages) and a Flask alternative
│   ├── config/           interactive config builder, AES-256-GCM key vault
│   └── alerts/ analysis/ tests/
└── deploy/               setup.sh, systemd units for the watchdog and dashboard
```

[PROJECT_MAP.md](PROJECT_MAP.md) lists every file in reading order with a one-line description.

---

## Known limits

Listed on purpose; a system you can trust is one whose limits are written down.

- **Oversized depth frames cause resyncs.** A frame with more than 128 changed levels per side is rejected and triggers a resync rather than being half-applied. In 2-minute live runs the I/O thread resynchronised 12 to 25 times (mostly for this reason, occasionally after a WebSocket read error) while still producing 0 sequence gaps and 0 ring drops. The planned fix is a variable-length or zero-copy ring element.
- **The book tracks the best 20 levels per side.** Deeper levels are not recovered as the top is consumed, which can only under-estimate liquidity, never invent a better price.
- **The raw recorder keeps at most 1,024 bytes per frame.** Longer frames are flagged as truncated, which limits how faithfully a busy-market session can be replayed.
- **Latency numbers come from a laptop under WSL2.** No isolated cores, no real-time priority, no kernel bypass. Production tails would need bare-metal tuning.
- **The heartbeat is event-driven.** The order thread writes the heartbeat file after each order, not on a timer (the design calls for every 100 ms), so the watchdog's 2-second staleness check needs a periodic heartbeat before it can supervise an engine that is idle. Crash, aborted-position and exit-code handling do not depend on it.
- **Order execution is built and tested for the Binance testnet**, and is deliberately opt-in for mainnet.

---

## Tech stack

| Layer | Technology |
|---|---|
| **Engine** | C++20 (GCC 13), CMake 3.22+, LTO, `-fno-exceptions -fno-rtti`, `pthread` affinity and `SCHED_FIFO`, `rdtsc` |
| **Libraries** | OpenSSL (TLS, HMAC-SHA256), simdjson 3.6.0 (JSON), GoogleTest 1.14.0. Nothing else |
| **Quality** | AddressSanitizer, UndefinedBehaviorSanitizer, ctest, strict warnings |
| **Control plane** | Python 3, Streamlit, Plotly, pandas, requests, cryptography |
| **Operations** | systemd units, WSL2 development workflow, shell build and setup scripts |

---

## Reviewer's tour

Short on time? These seven files show the engineering at its best:

| # | File | Why it is worth a few minutes |
|---|---|---|
| 1 | [SpscRing.hpp](engine/harness/inc/SpscRing.hpp) | A lock-free queue in one header: memory ordering, false sharing, compile-time guards |
| 2 | [CrossRateCalculator.cpp](engine/strategy/src/CrossRateCalculator.cpp) | Exact fixed-point triangle math with `__int128` and scale cancellation, derived in the comments |
| 3 | [BinanceBookSynchronizer.hpp](engine/exchange/inc/BinanceBookSynchronizer.hpp) | The exchange's snapshot-plus-diff protocol as an explicit state machine |
| 4 | [LegRiskStateMachine.cpp](engine/broker/src/LegRiskStateMachine.cpp) | Non-atomic three-leg execution with unwind paths and an inventory invariant |
| 5 | [ExchangeRulesGuard.hpp](engine/exchange/inc/ExchangeRulesGuard.hpp) | Fail-closed design and the exit-code contract with the supervisor |
| 6 | [engine_watchdog.py](python/watchdog/engine_watchdog.py) | Supervision policy as small, unit-tested pure functions |
| 7 | [ExchangeRulesGuardTests.cpp](engine/validation/src/ExchangeRulesGuardTests.cpp) | How safety logic is tested deterministically, without a network |

---

<div align="center">

Built by <a href="https://github.com/yashmathur865"><b>@yashmathur865</b></a> &middot; C++20 and Python &middot; July to November 2026

<sub>Educational engineering project. Not financial advice.</sub>

</div>
