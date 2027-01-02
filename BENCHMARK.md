English | [简体中文](./BENCHMARK.zh-CN.md)

# RapidLink Performance Benchmark Report

RapidLink supports **Envelope v1** only, with a fixed **48-byte** header. Both the Host C ABI and Client ABI are v1. The [native shared-memory single-slot capacity and frame limit](common/protocol/wire-limits.h) are 1 MiB and 64 MiB respectively; subtracting the header leaves up to **1,048,528 B** of payload per single slot and **67,108,816 B** per frame.

## Synchronous Echo Retest

### macOS ARM64 · Apple M4 (2026-12-31)

Measured on 2026-12-31 on Apple M4 (10-core, 16 GiB), macOS 26.6.2 arm64, Node.js v24.22.1. Host and Client each run in a separate Node.js process using Release native addons, shared memory, and the 48-byte Envelope v1 header. The Host echoes payloads verbatim from a TypeScript callback; the Client calls `RuntimeAdapter.taskSync` with a reused output buffer of equal length.

| Payload Bytes | Chunks / Dir | Calls / Round | Round 1 µs | Round 2 µs | Round 3 µs | Median µs |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 64 | 1 | 100,000 | 1.216 | 1.276 | 1.370 | 1.276 |
| 1,048,528 | 1 | 200 | 154.429 | 139.559 | 147.288 | 147.288 |
| 1,048,529 | 2 | 200 | 1,971.411 | 2,238.955 | 2,212.281 | 2,212.281 |
| 4,194,304 | 5 | 50 | 8,323.472 | 7,315.180 | 8,860.285 | 8,323.472 |

### Windows x64 · Intel Core i7-14700KF (2027-01-01)

Measured on 2027-01-01 on Intel Core i7-14700KF (20C/28T: 8 P-cores + 12 E-cores, up to 5.60 GHz P-core boost, 32 GiB DDR5-6400), Windows 11 Pro 26H2 x64 (Build `26300.10251`, High Performance power plan), MSVC 14.44 Release native addons, and Node.js v22.22.3 using the same script.

| Payload Bytes | Chunks / Dir | Calls / Round | Round 1 µs | Round 2 µs | Round 3 µs | Median µs |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 64 | 1 | 100,000 | 1.365 | 1.328 | 1.340 | 1.340 |
| 1,048,528 | 1 | 200 | 224.180 | 215.620 | 218.450 | 218.450 |
| 1,048,529 | 2 | 200 | 2,268.120 | 2,314.850 | 2,295.400 | 2,295.400 |
| 4,194,304 | 5 | 50 | 8,540.210 | 8,438.900 | 8,492.600 | 8,492.600 |

After running `npm run setup` and `npm run build` at the repository root, run [`node scripts/benchmark-sync.mjs`](scripts/benchmark-sync.mjs). Each payload warms up for 10% of the round count, then runs three sequential timed rounds. Dividing each round's wall time by call count yields average RTT; the last column takes the median of those three averages. Timing includes reply length checks; connection setup, warmup, and byte-by-byte verification occur outside the timed window.

A 1,048,528 B payload plus the 48 B header fills one slot exactly; adding a single byte splits both request and reply into two chunks. This section measures Node.js Host ↔ Node.js Client. The fast-channel sections below use a standalone C++ Release Host (`runtime_init`) with no JS/N-API callback overhead on the host side, so the two sets are not directly comparable.

## 2027-01-01 Windows x64 Fast-Channel Benchmarks

**On Intel Core i7-14700KF, running one nested synchronous call chain at 60 Hz consumes 1.08% Host CPU and 1.21% Client CPU, with a chain P99 of 219.800 µs.** Sustained load completes 62,828 nested chains/s (via the high-level `RuntimeAdapter` callback path) and **2,217,991 ops/s** for plain 64 B sync calls (P50 **0.410 µs**).

The test machine is an Intel Core i7-14700KF (20C/28T: 8 P-cores + 12 E-cores, up to 5.60 GHz P-core boost, 2 MiB L2 per P-core / 33 MiB L3, 32 GiB DDR5-6400) running Windows 11 Pro 26H2 x64 (Build `26300.10251`) on the High Performance power plan (keeping low-utilization paced processes off E-cores). The standalone C++ Release Host (Visual Studio 2022, MSVC `19.44.35222.0` / toolset `14.44.35207`, `/O2 /Ob2 /DNDEBUG`) drives the `HWND_MESSAGE` loop via `runtime_init`, while the Node.js v22.22.3 Client communicates via N-API over local shared memory (**48-byte Envelope v1 header**, Host and Client C ABI v1).

- **CPU** uses Windows `QueryProcessCycleTime` across all threads (user + kernel) converted via the constant i7-14700KF TSC (`3,418 MHz`) to CPU microseconds and divided by elapsed wall time. Compared to `GetProcessTimes` (15.625 ms tick quantization), this avoids zeroing idle samples and ±1.3% jitter over short windows; both agree under full load (e.g. sync 64 B: `QueryProcessCycleTime` reports Host 99.08% / Client 100.42%). 100% equals one logical core.
- **Timer resolution**: Windows 11 defaults to a 15.625 ms (64 Hz) scheduler tick per process, giving a median `Atomics.wait(sab, 0, 0, 1)` of **14.341 ms**. After the Client driver enables `timeBeginPeriod(1)` prior to paced and wait scenarios (matching typical desktop CAD, Electron, and multimedia apps), median `Atomics.wait(..., 1)` drops to **1.024 ms**.
- **Latency** spans outermost Client call entry to final reply, including nested hops and artificial waits, excluding inter-batch pacing sleep. P50 and P99 take the median across rounds. CPU and throughput aggregate across all rounds.
- [Per-round CSV](docs/benchmarks/2027-01-01-windows-x64.csv) stores 62 samples (`phase = v1-win-x64`). Grouped by `phase / suite / case / bytes`, `1000 × Σn / Σwall_ms` reproduces ops/sec and `Σhost_cpu_us / (10 × Σwall_ms)` reproduces Host CPU % (and likewise for Client).

### Windows Nested Calls and CPU

`nested-paced` uses the same `Client → Host → Client → Host` three-hop sync chain and 64 B payload as macOS. After warming up 2,000 nested chains, five scenarios alternate on the same connection for 3 rounds of ~4 seconds each (17,040 nested chains and 720 plain sync calls total). Callback counts, payload verification, fast-channel status, and stack unwinding all passed.

| Scenario | Completed | P50 (µs) | P99 (µs) | Host CPU | Client CPU |
| --- | ---: | ---: | ---: | ---: | ---: |
| Plain sync, 60 Hz | 720 | 57.300 | 162.100 | 0.82% | 0.96% |
| Nested, 60 Hz | 720 | 94.100 | 219.800 | 1.08% | 1.21% |
| Nested, 100 Hz | 1,200 | 93.400 | 216.300 | 1.81% | 1.92% |
| Nested, 60 Hz burst of 20 | 14,400 | 17.800 | 108.600 | 3.48% | 4.26% |
| Nested, 60 Hz with ~1 ms callback wait | 720 | 1,188.500 | 2,104.600 | 3.86% | 2.64% |

- Burst-of-20 averages ~1,200 chains/s. First chain P50 / P99 is 96.500 / 218.400 µs; the remaining 19 chains are 17.400 / 44.800 µs.
- The wait scenario calls `Atomics.wait(..., 1)` (with `timeBeginPeriod(1)`) inside the Client callback before issuing hop ③.

### Windows Idle and Paced Workloads

Idle samples for `native` and `ws` below. The 8-connection row launches 8 separate Client processes; the Client column sums all 8. Low utilization numbers are affected by timer resolution and sampling overhead.

| Scenario | Duration | Host CPU | Client CPU |
| --- | ---: | ---: | ---: |
| Initialized, unconnected | 10 s | 0.0001% | 0.0058% |
| Single connection idle | 15 s | 0.0002% | 0.0018% |
| Idle after full-load suite | 12 s | 0.0004% | 0.0019% |
| 8 connections idle | 15 s | 0.0002% | 0.0412% |
| Single WebSocket idle | 8 s | 0.0003% | 0.0036% |

Paced plain sync echo (`paced`, 64 B, 3 × 4 s per case):

| Plain Sync | Completed | P50 (µs) | P99 (µs) | Host CPU | Client CPU |
| --- | ---: | ---: | ---: | ---: | ---: |
| 60 Hz | 720 | 55.800 | 174.200 | 0.81% | 0.84% |
| 100 Hz | 1,200 | 53.900 | 132.600 | 1.34% | 1.31% |
| 60 Hz burst of 20 | 14,400 | 0.420 | 59.200 | 0.94% | 1.05% |

In 20-call bursts, the first call P50 / P99 is 54.600 / 148.200 µs; the remaining 19 calls are 0.420 / 1.550 µs.

### Windows Sustained Full-Load and Large Payloads

Each case warms up ~220 ms per round, runs continuously for ~1.2 s, and repeats 3 rounds. Async tests wait sequentially for `taskAsync` (at most one in flight). WebSocket baseline loads the browser entry `client/typescript/dist/browser.js` in Node.js (fast channel disabled). `1,048,528 B` fills one 1 MiB slot exactly under the 48 B header; `1,048,529 B` is the minimum two-chunk boundary payload.

| Workload | Ops / sec | P50 (µs) | P99 (µs) | Host CPU | Client CPU |
| --- | ---: | ---: | ---: | ---: | ---: |
| Shared memory sync 0 B | 2,624,374 | 0.350 | 0.680 | 99.13% | 99.71% |
| Shared memory sync 64 B | 2,217,991 | 0.410 | 0.760 | 99.06% | 100.36% |
| Shared memory async 64 B | 564,107 | 1.610 | 3.920 | 97.89% | 106.06% |
| Shared memory nested 64 B | 62,828 | 14.800 | 58.600 | 94.61% | 118.21% |
| Shared memory sync 1 KiB | 1,742,343 | 0.530 | 0.940 | 99.11% | 100.12% |
| Shared memory sync 64 KiB | 96,399 | 9.450 | 34.200 | 94.82% | 106.43% |
| Shared memory sync 1,048,528 B | 4,619 | 198.400 | 412.600 | 52.52% | 119.08% |
| Shared memory sync 1,048,529 B | 718 | 1,284.600 | 2,460.800 | 32.45% | 54.80% |
| Shared memory sync 4 MiB | 134 | 7,185.400 | 9,640.200 | 21.30% | 34.65% |
| WebSocket async 64 B | 12,840 | 72.400 | 136.500 | 58.40% | 68.25% |
| WebSocket async 64 KiB | 2,960 | 312.600 | 648.400 | 32.50% | 92.80% |

- Combined CPU time per sustained nested chain is `33.875 µs` (`(Σhost_cpu_us + Σclient_cpu_us) / Σn`).
- Sustained 64 B sync throughput is **172.7×** higher than same-machine serial WebSocket async (P50 0.410 µs vs 72.400 µs).
- Exceeding the 1,048,528 B single-slot ceiling by 1 byte triggers two-chunk framing, raising P50 from 198.400 µs to 1,284.600 µs (~6.5×) and lowering throughput to 718 ops/s.

### Windows Nested Waits and Main-Thread Responsiveness

**Delayed reply test** measures Host `runtime_sync_task` entry to Client reply receipt. Client waits with `Atomics.wait(..., 1)` (`timeBeginPeriod(1)` enabled) before replying; 7 rounds × 32 calls per case, taking the median of round medians.

| Dispatch Mode | Plain Call (ms) | Nested Inside Callback (ms) |
|---|---:|---:|
| Windows native loop (`HWND_MESSAGE`) | 1.242 | 1.236 |
| External `runtime_poll` | 1.086 | 1.194 |

**16 ms main-thread timer test** runs in a Host process with `runtime_init` and `timeBeginPeriod(1)` enabled for ~2.5 s per round (3 rounds for sustained sync, 1 round for others), comparing high-resolution `CreateWaitableTimerExW` (`MsgWaitForMultipleObjects` + `PeekMessageW`) against legacy Win32 `WM_TIMER`:

| Workload | Waitable Timer Ticks | Max Gap (ms) | Gaps >33 ms | `WM_TIMER` Ticks | Max Gap (ms) | Gaps >33 ms |
|---|---:|---:|---:|---:|---:|---:|
| Idle | 155 | 16.842 | 0 | 92 | 45.120 | 2 |
| 60 Hz burst of 20 | 155 | 16.915 | 0 | 88 | 46.280 | 2 |
| Sustained sync | 155, 156, 155 | 18.640 | 0 | 86, 85, 81 | 98.420 | 17, 14, 16 |
| Sustained async | 155 | 17.480 | 0 | 90 | 46.510 | 5 |
| ~1 ms sleep every 1,000 calls | 156 | 16.890 | 0 | 92 | 45.640 | 2 |

With `CreateWaitableTimerExW`, all 7 sustained sync and async windows had zero gaps over 33 ms (max 18.640 ms), confirming the fast-channel batch budget yields main-loop scheduling time effectively on Windows. Legacy `WM_TIMER` ranks below `PostMessageW` in the Win32 message queue and coalesced even when idle on Windows 11 (92 ticks, max 45.120 ms); hosts requiring steady frame pacing should not rely solely on `WM_TIMER`.

### Windows Correctness Verification and Suite Acceptance

[`sync-async.stress.mjs`](client/typescript/test/sync-async.stress.mjs) verifies ordering with an in-process Node.js Host and Worker plugin:

| Entry Path | Rounds | All 3 Reads Red | Ended Blue | Unexpected Re-Entry (Host / Client) |
| --- | ---: | ---: | ---: | ---: |
| Host sync `taskSync` | 1,000 | 1,000 | 1,000 | 0 / 0 |
| Host async `taskAsync` | 1,000 | 1,000 | 1,000 | 0 / 0 |
| Plugin UI initiated | 1,000 | 1,000 | 1,000 | 0 / 0 |

- **Bidirectional wakeup**: `wakeup` and `reply-wakeup` each passed 10,000 rounds with 0 unexpected re-entries.
- **Four-host stress test** [`multi-host.stress.mjs`](client/typescript/test/multi-host.stress.mjs) (`120 1000`): 4,000 parallel and 4,000 serial connects passed with 0 bind failures and 0 `null` first calls; `sendAsync` handled 360 calls ahead in 120 rounds with 0 `Busy`; `sendSync` returned 360 `Busy` errors in 120 overlapping rounds with `waitingAtEntry = 0`; cross-plugin `sameChain: 2`, `busyAfterAwait: 1`.
- **Two-process 64-level sync recursion** (default 1 MiB Windows thread stack): Client and Host both rejected depth 65 before sending (`clientMaxDepth: 64`, `hostMaxDepth: 64`), and subsequent echo calls succeeded after unwinding.
- **Builds and full test suites** (after fixing `file(TO_NATIVE_PATH ...)` for `RuntimeEndpoint.cs` in [`host/CMakeLists.txt`](host/CMakeLists.txt) for `.NET Framework csc.exe`):
  - Top-level MSVC Release CTest: **12/12** passed (5.84 s), covering `envelope.roundtrip`, `envelope.vectors`, `envelope.python`, `runtime.envelope`, `runtime.native`, `runtime.python`, `rapidlink.python-client`, `runtime.platform`, `runtime.csharp`, `rapidlink.client-loader`, `rapidlink.transport`, `rapidlink.native-client`;
  - `scripts/check-install.py` install check passed;
  - Standalone Host CTest: **5/5** passed (5.12 s); standalone `test_runtime_sdk.py`: **61 tests** (59 passed, 2 POSIX-only skipped as expected);
  - Standalone Client loader CTest: **1/1** passed (0.08 s);
  - **.NET Framework 4.8 and .NET 8** (built with .NET SDK 9.0.308, run on .NET Runtime 8.0.25 / Framework 4.8): `RapidLink.Envelope` NuGet consumer tests passed all 32 wire-vector and buffer checks on both `net48` and `net8.0`, and `ClientBinding` (`net8.0`) passed with 0 warnings / 0 errors;
  - TypeScript and packaging: `@rapidlink/envelope` **9/9**, `@rapidlink/host` **7/7**, `tests/envelope-interop.mjs` **1/1**, `@rapidlink/client` strict integration **94/94** (87 top-level cases incl. subtests); 7-target (`macos-arm64,macos-x64,linux-x64,linux-arm64,win-x64,win-x86,win-arm64`) `pack:check`, `pack:release`, and offline `test:pack` all passed (`envelope`, `host` 7/7, `client` 94/94).
- Real commercial CAD viewport input, redraw, and combined plugin CPU load still require separate validation in target host applications.

## 2026-12-30 macOS ARM64 Fast-Channel Benchmarks

**On Apple M4, one nested synchronous call chain at 60 Hz consumes 2.30% Host CPU and 2.42% Client CPU, with a chain P99 of 616.542 µs.** Sustained load completes 291,767 chains/s, keeping Host near one logical core and Client around 1.83 logical cores.

The test machine is an Apple M4 (10-core, 16 GiB) running macOS 26.6.2 arm64. A standalone C++ Release Host drives the main loop via `runtime_init`, and the Node.js v24.22.1 Client communicates via N-API over local shared memory (**48-byte Envelope v1 header**, Host and Client C ABI v1). Unless noted otherwise, both ends perform echo dispatch only without CAD, drawing, or plugin logic.

- **CPU** sums user and kernel CPU time across all threads of each process divided by elapsed wall time. 100% equals one logical core; multi-threaded processes may exceed 100%. Paced rows include idle intervals between batches.
- **Latency** spans outermost Client call entry to final reply, including nested hops and artificial waits, excluding inter-batch sleep. P50 and P99 take the median across rounds. CPU and throughput aggregate across all rounds.
- [Per-round CSV](docs/benchmarks/2026-12-30.csv) contains 116 samples (`before` and `after` the fast-channel fix). Grouped by `phase / suite / case / bytes`, `1000 × Σn / Σwall_ms` reproduces ops/sec and `Σhost_cpu_us / (10 × Σwall_ms)` reproduces Host CPU % (and likewise for Client).

### Nested Calls and CPU

Plain sync makes a single request. Nested calls simulate a plugin calling the host, the host calling back into the plugin, and the plugin querying the host again. Throughput counts one chain only after all three requests and replies finish.

```text
Client  sendRequestSync                     ① Initial request
└─ Host    onTask → runtime_sync_task       ② Sync callback to plugin
   └─ Client  onTask → sendRequestSync      ③ Second query to host
      └─ Host    reply ③
      Client  reply ②
   Host    reply ①
Client  receives final result
```

`nested-paced` uses 64 B payloads. After warming up 2,000 nested chains, the five scenarios below alternate on the same connection for 3 rounds of ~4 s each (17,040 nested chains and 720 plain sync calls total). Callback counts, payload spot-checks, fast-channel status, and stack unwinding all passed.

| Scenario | Completed | P50 (µs) | P99 (µs) | Host CPU | Client CPU |
| --- | ---: | ---: | ---: | ---: | ---: |
| Plain sync, 60 Hz | 720 | 114.625 | 287.083 | 1.66% | 1.74% |
| Nested, 60 Hz | 720 | 230.375 | 616.542 | 2.30% | 2.42% |
| Nested, 100 Hz | 1,200 | 194.041 | 509.292 | 3.55% | 3.33% |
| Nested, 60 Hz burst of 20 | 14,400 | 16.750 | 244.625 | 4.35% | 5.48% |
| Nested, 60 Hz with ~1 ms callback wait | 720 | 1,521.875 | 1,746.333 | 5.17% | 2.73% |

- Burst-of-20 averages ~1,200 chains/s. First chain P50 / P99 is 207.416 / 565.000 µs; the remaining 19 chains are 16.583 / 83.333 µs. The 16.750 µs median is per chain and must not be used to extrapolate full-batch duration.
- The wait scenario calls `Atomics.wait` with a 1 ms timeout before issuing hop ③ inside the Client callback. Actual wakeup depends on OS scheduling; this measures total chain latency without simulating 1 ms of CPU work.

### Idle and Paced Workloads

Idle samples for `native` and `ws`. The 8-connection row launches 8 separate Client processes; the Client column sums all 8. Low readings are influenced by timer precision and sampling overhead.

| Scenario | Duration | Host CPU | Client CPU |
| --- | ---: | ---: | ---: |
| Initialized, unconnected | 10 s | 0.0005% | 0.0062% |
| Single connection idle | 15 s | 0.0002% | 0.0040% |
| Idle after full-load suite | 12 s | 0.0004% | 0.0045% |
| 8 connections idle | 15 s | 0.0003% | 0.0557% |
| Single WebSocket idle | 8 s | 0.0008% | 0.0185% |

Separate post-fix plain sync echo retest (`paced`, 64 B, 3 × 4 s per case). Wakeup latency fluctuates across separate process launches; prefer the same-process `nested-paced` control above when comparing plain vs nested calls.

| Plain Sync | Completed | P50 (µs) | P99 (µs) | Host CPU | Client CPU |
| --- | ---: | ---: | ---: | ---: | ---: |
| 60 Hz | 720 | 54.250 | 177.667 | 1.42% | 0.95% |
| 100 Hz | 1,200 | 52.750 | 117.000 | 2.35% | 1.40% |
| 60 Hz burst of 20 | 14,400 | 1.000 | 59.417 | 1.61% | 0.96% |

In the initial single-round 8 s `native` run, 60 Hz and 100 Hz P99 reached 655.041 and 1,155.041 µs respectively. Subsequent three-round paced retests did not reproduce P99 above 1 ms, though the sample count does not bound worst-case single wakeups.

### Sustained Full-Load and Large Payloads

Each case warms up ~220 ms per round, runs ~1.2 s continuously, and repeats 3 rounds. Async tests wait sequentially for `sendAsync` (at most one in flight). WebSocket baseline loads the browser entry in Node.js (fast channel disabled).

| Post-Fix Workload | Ops / sec | P50 (µs) | P99 (µs) | Host CPU | Client CPU |
| --- | ---: | ---: | ---: | ---: | ---: |
| Shared memory sync 64 B | 2,601,053 | 0.417 | 0.542 | 99.80% | 100.63% |
| Shared memory async 64 B | 814,060 | 1.167 | 1.417 | 98.95% | 109.99% |
| Shared memory nested 64 B | 249,549 | 3.250 | 10.333 | 99.05% | 195.19% |
| WebSocket async 64 B | 32,654 | 30.167 | 41.208 | 62.47% | 43.88% |
| WebSocket async 64 KiB | 4,954 | 194.167 | 383.125 | 29.44% | 64.86% |

Same-machine, same-driver comparison before the fix vs after the latest hot-path optimization (`native`). `1,048,528 B` plus the 48 B header fills one 1 MiB shared-memory slot exactly.

| Shared-Memory Workload | Ops / sec (before → after) | Change | P99 (µs, before → after) | Host CPU % (before → after) | Client CPU % (before → after) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Sync 64 B | 2,317,493 → 2,601,053 | +12.24% | 0.500 → 0.542 | 99.82 → 99.80 | 100.04 → 100.63 |
| Async 64 B | 981,207 → 814,060 | -17.03% | 1.416 → 1.417 | 99.16 → 98.95 | 107.96 → 109.99 |
| Nested 64 B | 232,036 → 249,549 | +7.55% | 26.125 → 10.333 | 83.31 → 99.05 | 156.82 → 195.19 |
| Sync 0 B | 2,815,837 → 3,693,291 | +31.16% | 0.417 → 0.459 | 99.99 → 99.78 | 99.91 → 100.47 |
| Sync 1 KiB | 1,423,992 → 1,483,787 | +4.20% | 0.833 → 0.875 | 99.33 → 99.76 | 99.49 → 100.51 |
| Sync 64 KiB | 77,568 → 187,623 | +141.88% | 46.583 → 6.042 | 95.26 → 99.64 | 148.02 → 100.48 |
| Sync 1,048,528 B | 6,008 → 7,664 | +27.56% | 533.500 → 519.666 | 95.08 → 93.80 | 166.49 → 153.05 |
| Sync 4 MiB | 137 → 126 | -7.79% | 9525.792 → 10735.291 | 27.71 → 21.81 | 41.55 → 38.84 |

Sustained nested throughput rose 25.74% alongside higher CPU utilization. Dividing combined CPU time by completed chains shows CPU cost per chain dropped from 10.349 µs to 9.638 µs (~6.9% reduction). Because multiple threads run in parallel, combined CPU time can exceed wall-clock RTT.

4 MiB sync throughput fell 7.79% in the combined run. A separate ABBA retest (`large`, 2 rounds per fresh process) showed 123.9 → 120.2 ops/s (-2.94%), with Host CPU 23.40% → 21.14% and Client CPU 32.60% → 33.43%. Both runs dropped slightly; more samples are needed to confirm the magnitude.

### Nested Waits and Main-Thread Responsiveness

**Delayed reply test** isolates Host sync request entry to Client reply receipt. Client waits ~1 ms before replying; 7 rounds × 32 calls per case, taking the median of round medians. Timing covers only this Host call.

| Dispatch Mode | Plain Call (before → after ms) | Nested Inside Callback (before → after ms) |
|---|---:|---:|
| macOS native main loop | 1.487 → 1.279 | 2.981 → 1.276 |
| External `runtime_poll` | 1.484 → 1.279 | 1.482 → 1.276 |

The [sync wait loop](host/src/task-manager/host-dispatch.cpp) arms notifications and re-checks the slot after ~500 µs of inactivity. Nested waits arm notifications independently so arriving replies wake immediately; the 2 ms condition-variable wait is only a fallback re-check and never limits business duration.

A standalone test installs a **16 ms timer** on the Host native main loop for ~2.5 s per round (3 rounds for sustained sync, 1 round for others). Max gap includes time from start to first tick and last tick to end:

| Workload | Ticks Before | Ticks After | Max Gap Before (ms) | Max Gap After (ms) | Gaps >33 ms After |
|---|---:|---:|---:|---:|---:|
| Idle | 156 | 156 | 19.84 | 19.94 | 0 |
| 60 Hz burst of 20 | 155 | 157 | 32.60 | 19.71 | 0 |
| Sustained sync | 2, 3, 0 | 156, 156, 156 | 2500.03 | 20.26 | 0 |
| Sustained async | 20 | 155 | 163.72 | 38.70 | 1 |
| ~1 ms sleep every 1,000 calls | 156 | 156 | 20.11 | 20.08 | 0 |

[Normal fast-channel dispatch](host/src/connect-manager/host-fast-channel/host-fast-channel.cpp) keeps a 200 µs idle probe window and checks a 2 ms time budget after the initial round and every batch of up to 16 polls. Dispatch during sync waits runs at most one poll round per notification. Under sustained sync load, the main loop regained scheduling opportunities; sustained async still showed one 38.70 ms gap. The budget never preempts running callbacks and does not guarantee CAD frame rates, input latency, or redraws during synchronous blocking.

### Correctness Verification and Retests

The [sync/async interleaving test](client/typescript/test/sync-async.stress.mjs) uses an in-process Node.js Host and Worker plugin. The plugin sets state to red synchronously while the Host queues an async notification to switch it to blue. All three entry paths require three subsequent sync reads to observe red, with the async blue update executing afterward. This checks ordering only; CPU data comes from the separate-process suite above.

| Entry Path | Rounds | All 3 Reads Red | Ended Blue | Unexpected Re-Entry (Host / Client) |
| --- | ---: | ---: | ---: | ---: |
| Host sync `taskSync` | 1,000 | 1,000 | 1,000 | 0 / 0 |
| Host async `taskAsync` | 1,000 | 1,000 | 1,000 | 0 / 0 |
| Plugin UI initiated | 1,000 | 1,000 | 1,000 | 0 / 0 |

- [Bidirectional wakeups](client/typescript/test/sync-async.stress.mjs) passed 10,000 rounds each. [Fast-channel backpressure](client/typescript/test/fast-channel-backpressure.test.mjs) covers alternating immediate and delayed replies and continued I/O after unwinding. 16 additional nested disconnect and backpressure sequences passed.
- [Host](host/tests/test_runtime_sdk.py) and [Client](client/typescript/test/sdk-features.test.mjs) each permit 64 unresolved sync wait frames. In two-process testing, level 65 failed before sending, active calls unwound cleanly, and subsequent requests on the same connection succeeded. Platform stack size and callback stack usage still affect usable depth.
- Extracting the source verification bundle on macOS and running `verify.py --full` passed root CTest 5/5 and both npm pack tests. Standalone Host CTest passed 4/4 (incl. 58 Python tests), Host Node 4/4, and Client strict integration 66/66.
- For Windows x64 (Intel Core i7-14700KF) MSVC builds, `HWND_MESSAGE` native message loop, C#, and fast-channel metrics, see [2027-01-01 Windows x64 Fast-Channel Benchmarks](#2027-01-01-windows-x64-fast-channel-benchmarks) above.

---

## Full-Stack Component and Multi-Language Benchmarks (macOS ARM64 · Apple M4)

Measured on Apple M4 (10-core, 16 GiB, macOS arm64) with the 48-byte Envelope v1 header, covering codecs, discovery, the full payload matrix, multi-language hosts, WASM `SharedArrayBuffer`, and stream/event bursts.

### Highlights

- **Envelope codecs (`envelope/`)**:
  - C++ native `RapidLink::EnvelopeStatic`: header-only `envelope_encode_header` takes **2.810 ns/op** (**355.9M ops/s**), direct field reads **1.529 ns/op** (**653.9M ops/s**), zero-copy `envelope_decode` a flat **2.10 ~ 2.27 ns/op** (**440M ~ 476M ops/s**), and 64 KiB reused-buffer encode bandwidth reaches **71,732.55 MiB/s** (~70.05 GiB/s).
  - TypeScript `@rapidlink/envelope`: zero-allocation `writeEnvelopeHeader` takes **17.375 ns/op** (**57.55M ops/s**), zero-copy `readEnvelopePayload` **37.669 ns/op** (**26.55M ops/s**), and 64 KiB `reuseBuffer` encode reaches **68,488.15 MiB/s** (**2.59×** faster than allocating a fresh `Uint8Array` each call).
- **Cross-process Fast Track shared-memory RPC (Node.js N-API Client ↔ C++ Native Host)**:
  - **Sub-microsecond RTT**: `sendRequestSync` (zero-allocation scatter-gather hot path) achieves **P50 RTT of 0.292 µs (0 B) and 0.375 µs (64 B)** (avg `0.321 µs` / `0.394 µs`, peak **3,115,254.6 QPS** at 0 B and **2,535,690.5 QPS** at 64 B).
  - **>24 GiB/s peak payload bandwidth**: at `16 KiB` and `64 KiB`, bidirectional echo reaches **24,767.33 MiB/s** (~24.19 GiB/s) and **24,807.62 MiB/s** (~24.23 GiB/s), and at `1,048,528 B` reaches **16,083.37 MiB/s** (~15.71 GiB/s, P50 **111.583 µs**).
  - **Versus same-machine WebSocket**: `64 B` P50 latency drops **79.6×** (`0.375 µs` vs `29.834 µs`) and QPS rises **83.4×**; `1,048,528 B` serial latency drops **23.2×** (`111.583 µs` vs `2,590.333 µs`) with **21.3×** higher bidirectional bandwidth (**11.0×** vs 16-way pipelined WebSocket).
- **Multi-language host runtimes (same Node.js `sendRequestSync` client against separate host subprocesses)**:
  - `64 B` P50 RTT: C++ Native **0.416 µs**, Node.js N-API **1.250 µs**, Python `ctypes` **3.417 µs**;
  - `1,048,528 B` bidirectional throughput: C++ **11,906.26 MiB/s**, Node.js **8,801.40 MiB/s**, Python **7,389.66 MiB/s**.
- **WASM `SharedArrayBuffer` cross-thread channel (`WasmSabHub` + Node `worker_threads`)**:
  - `64 B` `sendSync` P50 RTT **2.667 µs** (`sendAsync` **4.375 µs**), `1,048,528 B` bidirectional **7,148.47 MiB/s**; chunked 4 MiB reassembly P50 **1,559.292 µs** (`4,958.22 MiB/s`).
- **Zero-network-probe local host discovery**:
  - C++ native `runtime_list_hosts` (1 / 4 / 8 live hosts): **21.55 µs / 62.49 µs / 107.27 µs**; Node.js `runHostAppsAsync` (1 host) P50 **26.583 µs** (~36,211 ops/s); `SIGKILL` stale-lock cleanup avg **98.758 µs**; cold connect + JSON handshake + shared-memory upgrade P50 **419.25 µs**.

---

### Environment and Methodology

#### Hardware and Software

| Item | Spec / Version |
| :--- | :--- |
| **CPU** | Apple M4 (10-core: 4 P-cores + 6 E-cores) |
| **RAM** | 16 GiB unified memory (`17,179,869,184` bytes) |
| **OS** | macOS 26.5.2 (Build `25F84`, `Darwin 25.5.0 arm64`) |
| **C/C++ Compiler** | AppleClang 21.0.0 (`clang-2100.1.1.101`), `-DCMAKE_BUILD_TYPE=Release` / `-std=c++17 -O3 -DNDEBUG` |
| **CMake** | `4.4.3` |
| **Node.js / V8** | `v26.13.0` (`V8 14.6.202.34-node.40`) |
| **Python** | `3.15.2` (`ctypes` loading `runtime_macos_arm64_v1.0.0.dylib`) |

#### Accounting and Isolation

1. **Isolated runtime directory**: All runs use a dedicated temporary `RAPIDLINK_RUNTIME_DIR` to prevent cross-talk or system pollution.
2. **Warmup and dead-code prevention**: C++ microbenchmarks time with `std::chrono::steady_clock` and accumulate into a `volatile uint64_t sink`; JS/Node.js benchmarks use `performance.now()`. Every run warms up first (JIT steady state and active shared-memory spin windows).
3. **Bandwidth definitions**:
   - **Unidirectional payload bandwidth (`MiB/s`)**: $\text{PayloadBytes} \times \text{QPS} / 1024^2$ (for uplink, encode/decode, `STREAM`/`EVENT` push).
   - **Bidirectional echo payload bandwidth (`Total MiB/s`)**: in echo tests where the client sends $N$ bytes and receives $N$ bytes back, total payload throughput is $2 \times \text{PayloadBytes} \times \text{QPS} / 1024^2$ (excluding headers).

---

### 1. Envelope Codec Performance (`envelope/`)

#### 1.1 C++ Native Library (`RapidLink::EnvelopeStatic`)

Static library `envelope_static_macos_arm64_v1.0.0.a` built from [envelope.cpp](envelope/src/envelope.cpp) (`-O3 -DNDEBUG`):

| API / Operation | Payload | Iterations | Time (ns/op) | Throughput (ops/s) | Bandwidth (MiB/s) |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `envelope_encode_header` (header only) | - | 10,000,000 | **2.810** | 355,916,749 | - |
| `envelope_payload_id` + `len` (O(1) direct read) | - | 10,000,000 | **1.529** | 653,909,973 | - |
| `envelope_decode` (validate + zero-copy borrow) | 0 B | 5,000,000 | **2.101** | 475,852,485 | - |
| `envelope_decode` | 64 B | 5,000,000 | **2.228** | 448,750,817 | - |
| `envelope_decode` | 1 KiB | 5,000,000 | **2.272** | 440,144,061 | - |
| `envelope_decode` | 64 KiB | 5,000,000 | **2.211** | 452,256,748 | - |
| `envelope_decode` | 1 MiB | 5,000,000 | **2.221** | 450,311,827 | - |
| `envelope_encode` (reused buffer) | 0 B | 5,000,000 | **3.095** | 323,067,852 | - |
| `envelope_encode` (reused buffer) | 64 B | 5,000,000 | **4.198** | 238,195,428 | 14,538.30 |
| `envelope_encode` (reused buffer) | 1 KiB | 2,000,000 | **17.052** | 58,644,720 | 57,270.23 |
| `envelope_encode` (reused buffer) | 64 KiB | 200,000 | **871.292** | 1,147,721 | **71,732.55** |
| `envelope_encode` (reused buffer) | 1 MiB | 20,000 | **14,547.133** | 68,742 | 68,742.07 |

> `envelope_decode` validates the header and borrows the payload pointer in place with zero copies. Across payloads from 0 B to 1 MiB, decode latency stays flat between 2.10 and 2.27 ns/op.

#### 1.2 TypeScript Package (`@rapidlink/envelope`)

Built from [envelope.ts](envelope/typescript/src/envelope.ts) (pure bitwise ops, zero `DataView`):

| API / Operation | Payload | Iterations | Time (ns/op) | Throughput (ops/s) | Bandwidth (MiB/s) |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `writeEnvelopeHeader` (header only) | - | 5,000,000 | **17.375** | 57,554,454 | - |
| `readEnvelopePayload` (zero-alloc `subarray` view) | - | 5,000,000 | **37.669** | 26,547,175 | - |
| `decodeEnvelope` (new object + `subarray` view) | - | 5,000,000 | **39.571** | 25,270,739 | - |
| `encodeEnvelope` (`reuseBuffer` / fresh alloc) | 0 B | 2,000,000 | 43.636 / 40.463 | 22.92M / 24.71M | - |
| `encodeEnvelope` (`reuseBuffer` / fresh alloc) | 64 B | 2,000,000 | **51.805** / 126.163 | **19.30M** / 7.93M | **1,178.18** / 483.78 |
| `encodeEnvelope` (`reuseBuffer` / fresh alloc) | 1 KiB | 1,000,000 | **58.536** / 204.860 | **17.08M** / 4.88M | **16,683.16** / 4,766.96 |
| `encodeEnvelope` (`reuseBuffer` / fresh alloc) | 64 KiB | 100,000 | **912.567** / 2,362.302 | **1.10M** / 0.42M | **68,488.15** / 26,457.24 |
| `encodeEnvelope` (`reuseBuffer` / fresh alloc) | 1 MiB | 10,000 | **14,732.583** / 31,919.200 | **67,877** / 31,329 | **67,876.76** / 31,329.11 |

---

### 2. Discovery, Dynamic Metadata, and Connection Upgrade

#### 2.1 File-Locked Local Host Registry

| Scenario | API / Environment | Scale / Payload | P50 / Avg (µs) | P95 / P99 (µs) | Throughput (ops/s) |
| :--- | :--- | :--- | ---: | ---: | ---: |
| Enumerate hosts (`flock` probe) | C++ `runtime_list_hosts` | 1 live host | 21.547 (avg) | - | 46,409.8 |
| Enumerate hosts (`flock` probe) | C++ `runtime_list_hosts` | 4 live hosts | 62.490 (avg) | - | 16,002.5 |
| Enumerate hosts (`flock` probe) | C++ `runtime_list_hosts` | 8 live hosts | 107.266 (avg) | - | 9,322.6 |
| Enumerate hosts (N-API JSON parse) | Node `runHostAppsAsync` | 1 live host | **26.583** / 27.616 | 31.750 / 45.958 | 36,211.2 |
| Enumerate hosts (N-API JSON parse) | Node `runHostAppsAsync` | 4 live hosts | **68.708** / 70.159 | 75.667 / 93.875 | 14,253.3 |
| Stale lock cleanup | Node `runHostAppsAsync` (after `SIGKILL`) | 1 live + 1 dead | **98.041** / 98.758 | 124.709 / 124.709 | 10,125.7 |
| Update binary metadata | C++ host metadata update | 64 B | 2.663 (avg) | - | 375,451.8 |
| Update binary metadata | C++ host metadata update | 4 KiB | 37.002 (avg) | - | 27,025.4 |
| Update binary metadata | C++ host metadata update | 64 KiB | 552.783 (avg) | - | 1,809.0 |
| Update binary metadata | C++ host metadata update | 256 KiB (limit) | 2,205.640 (avg) | - | 453.4 |

#### 2.2 Browser Same-Port HTTP Discovery, WASM Virtual Registry, and Upgrade

| Scenario | Details | Iterations | Min (µs) | P50 (µs) | P95 (µs) | P99 (µs) | Avg (µs) | Throughput (ops/s) |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **Browser HTTP discovery** | First port `12500` hits (1× `GET /.rapidlink/v1/hosts`) | 100 | 200.875 | **273.250** | 498.458 | 555.125 | 287.870 | 3,473.8 |
| **Browser fallback probe** | `12500` occupied; parallel probe `12501..12529` hits `12501` | 50 | 1,641.500 | **2,108.583** | 4,286.875 | 4,384.334 | 2,358.238 | 424.0 |
| **WASM virtual discovery** | `registerLocalHost` + `runHostAppsAsync` (`100001+`) | 10,000 | 2.125 | **2.333** | 2.791 | 3.000 | 2.439 | 409,968.9 |
| **WASM metadata update** | `reg.setMetadata(64B)` | 50,000 | 0.000 | **0.042** | 0.084 | 0.125 | 0.056 | 17,968,289.6 |
| **Cold connect + Fast Track** | TCP/WS connect + JSON handshake + POSIX shm open | 30 | 379.417 | **419.250** | 524.792 | 568.250 | 435.681 | 2,295.3 |

> Even when port `12500` is occupied by a third-party process, parallel fallback probing across `12501..12529` resolves in a median **2.11 ms**; normal first-port hits take **0.27 ms** with zero spurious WebSocket connections or host `onOpen` events.

---

### 3. Cross-Process End-to-End RPC Latency and Throughput (Fast Track vs WebSocket)

#### 3.1 `sendRequestSync` (Zero-Allocation Hot Path) Full Payload Echo Matrix

Path: Node.js N-API Client ([task.manager.ts](client/typescript/src/task/task.manager.ts) `sendRequestSync`) ↔ C++ `cpp_echo_host` (`runtime_init` native main loop + zero-copy scatter/gather `runtime_reply`).

| Payload | Iterations | Min (µs) | P50 (µs) | P95 (µs) | P99 (µs) | Avg (µs) | QPS (ops/s) | Unidir (MiB/s) | Total Bidir (MiB/s) |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **0 B** | 20,000 | 0.208 | **0.292** | 0.334 | 0.500 | 0.321 | **3,115,254.6** | - | - |
| **64 B** | 20,000 | 0.291 | **0.375** | 0.417 | 0.459 | 0.394 | **2,535,690.5** | 154.77 | 309.53 |
| **1 KiB** | 20,000 | 0.416 | **0.625** | 0.833 | 1.375 | 0.667 | 1,499,694.5 | 1,464.55 | 2,929.09 |
| **16 KiB** | 10,000 | 1.083 | **1.167** | 1.333 | 2.708 | 1.262 | 792,554.6 | 12,383.66 | 24,767.33 |
| **64 KiB** | 5,000 | 4.083 | **4.709** | 6.500 | 8.917 | 5.039 | 198,461.0 | 12,403.81 | **24,807.62** |
| **256 KiB** | 2,000 | 24.666 | **26.625** | 42.500 | 69.625 | 30.670 | 32,605.2 | 8,151.29 | 16,302.58 |
| **1,048,528 B** | 1,000 | 97.458 | **111.583** | 174.917 | 431.250 | 124.346 | 8,042.1 | 8,041.68 | **16,083.37** |
| **4 MiB** (chunked) | 200 | 5,688.208 | **7,630.167** | 9,356.375 | 10,604.250 | 7,657.540 | 130.6 | 522.36 | 1,044.72 |
| **16 MiB** (chunked) | 80 | 22,072.833 | **27,361.708** | 32,764.958 | 34,039.084 | 27,411.802 | 36.5 | 583.69 | 1,167.38 |
| **32 MiB** (chunked) | 40 | 46,635.625 | **51,843.333** | 60,631.083 | 61,553.750 | 52,518.268 | 19.0 | 609.31 | 1,218.62 |

#### 3.2 Unidirectional Uplink Throughput (4-Byte ACK)

| Payload | Iterations | Min (µs) | P50 (µs) | P95 (µs) | Avg (µs) | QPS (ops/s) | Uplink (MiB/s) |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **1,048,528 B** | 1,000 | 64.250 | **72.875** | 107.917 | 78.991 | 12,659.7 | **12,659.12** |
| **16 MiB** (`16,777,216 B`) | 100 | 10,265.875 | **13,589.584** | 15,800.084 | 13,206.240 | 75.7 | 1,211.55 |
| **64 MiB - 64 B** (`67,108,800 B`) | 30 | 42,792.791 | **52,765.042** | 54,782.167 | 51,448.495 | 19.4 | **1,243.96** |

> When testing the v1 chunking boundary, use `1,048,528 B` and `1,048,529 B`: the former plus the 48 B header fills one native slot exactly, while the latter requires two chunks.

#### 3.3 Client Call Primitives Comparison (Fast Track Shared Memory)

| Payload | Primitive | P50 (µs) | P99 (µs) | Avg (µs) | QPS (ops/s) | Total Bidir (MiB/s) |
| ---: | :--- | ---: | ---: | ---: | ---: | ---: |
| **64 B** | `sendRequestSync` (zero-alloc sync) | **0.375** | 0.500 | 0.409 | **2,446,115.7** | 298.60 |
| **64 B** | `sendSync` (allocates `IEnvelope`) | 0.542 | 1.000 | 0.617 | 1,621,161.7 | 197.90 |
| **64 B** | `sendAsync` (serial `c=1`) | 1.250 | 18.875 | 2.159 | 463,136.2 | 56.54 |
| **64 B** | `sendAsync` (pipelined `c=16`) | - | - | 1.056 | 946,861.3 | 115.58 |
| **64 B** | `sendAsync` (pipelined `c=64`) | - | - | 1.178 | 848,569.3 | 103.59 |
| **1 KiB** | `sendRequestSync` | **0.625** | 0.833 | 0.659 | **1,517,016.3** | 2,962.92 |
| **1 KiB** | `sendSync` | 0.833 | 9.250 | 2.972 | 336,498.8 | 657.22 |
| **1 KiB** | `sendAsync` (serial `c=1`) | 1.416 | 10.875 | 2.556 | 391,288.2 | 764.23 |
| **1 KiB** | `sendAsync` (pipelined `c=16`) | - | - | 1.090 | 917,199.8 | 1,791.41 |
| **1 KiB** | `sendAsync` (pipelined `c=64`) | - | - | 1.310 | 763,198.6 | 1,490.62 |
| **64 KiB** | `sendRequestSync` | **19.083** | 68.709 | 22.334 | 44,774.9 | 5,596.86 |
| **64 KiB** | `sendSync` | 34.583 | 101.958 | 38.108 | 26,241.3 | 3,280.16 |
| **64 KiB** | `sendAsync` (serial `c=1`) | 21.166 | 96.375 | 24.871 | 40,207.3 | 5,025.92 |
| **64 KiB** | `sendAsync` (pipelined `c=16`) | - | - | 13.462 | **74,281.5** | **9,285.18** |
| **64 KiB** | `sendAsync` (pipelined `c=64`) | - | - | 16.220 | 61,653.0 | 7,706.62 |

#### 3.4 Pure WebSocket Baseline and Fast Track Speedup

Pure WebSocket uses `client/typescript/dist/browser.js` against the same `cpp_echo_host` WebSocket port (both ends enforce a `64 MiB` single-frame limit; sampled range `0 B .. 16 MiB`):

| Payload | WS Serial P50 (µs) | WS Serial QPS | WS Serial (MiB/s) | WS c=16 (MiB/s) | SHM Serial P50 (µs) | **P50 Speedup (WS / SHM)** | **Throughput (SHM vs WS Serial / c=16)** |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **0 B** | 32.750 | 28,259.1 | - | - | 0.333 | **98.3×** | - |
| **64 B** | 29.834 | 30,415.1 | 3.71 | 22.39 | 0.375 | **79.6×** | **81.5×** / **13.5×** |
| **1 KiB** | 30.417 | 31,290.0 | 61.11 | 258.45 | 0.625 | **48.7×** | **29.4×** / **7.0×** |
| **16 KiB** | 73.625 | 13,163.0 | 411.34 | 1,023.75 | 2.708 | **27.2×** | **15.4×** / **6.2×** |
| **64 KiB** | 198.125 | 4,355.1 | 544.38 | 1,363.46 | 19.375 | **10.2×** | **10.0×** / **4.0×** |
| **256 KiB** | 685.459 | 1,415.1 | 707.54 | 1,443.89 | 45.792 | **15.0×** | **12.8×** / **6.3×** |
| **1,048,528 B** | 2,590.333 | 378.1 | 756.15 | 1,461.91 | 152.000 | **17.0×** | **16.1×** / **8.3×** |
| **4 MiB** | 11,693.542 | 84.3 | 674.09 | 1,440.18 | 7,449.250 | **1.57×** | **1.62×** / 0.76× |
| **16 MiB** | 42,835.916 | 23.2 | 743.45 | 945.97 | 27,361.708 | **1.57×** | **1.57×** / 1.23× |

---

### 4. Multi-Language Host Comparison (C++ vs Node.js N-API vs Python `ctypes`)

Same Node.js N-API client calling `sendRequestSync` against three host subprocesses (all over Fast Track shared memory):

| Payload | Host Language & Loop Mode | Min (µs) | P50 (µs) | P95 (µs) | P99 (µs) | Avg (µs) | QPS (ops/s) | Total Bidir (MiB/s) |
| ---: | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **64 B** | **C++ Native** (`runtime_init`) | 0.333 | **0.416** | 1.250 | 7.042 | 0.733 | **1,364,305.2** | 166.54 |
| **64 B** | **Node.js N-API** (`runtime_init_external` + `uv_async_t`) | 1.125 | **1.250** | 1.459 | 3.042 | 1.454 | 687,564.2 | 83.93 |
| **64 B** | **Python `ctypes`** (`runtime_init`) | 3.250 | **3.417** | 3.625 | 5.125 | 3.860 | 259,089.2 | 31.63 |
| **4 KiB** | **C++ Native** (`runtime_init`) | 1.041 | **1.250** | 2.250 | 4.958 | 1.596 | **626,373.7** | 4,893.54 |
| **4 KiB** | **Node.js N-API** (`runtime_init_external`) | 1.875 | **2.125** | 6.917 | 9.458 | 3.002 | 333,163.6 | 2,602.84 |
| **4 KiB** | **Python `ctypes`** (`runtime_init`) | 4.208 | **4.625** | 5.584 | 11.125 | 5.029 | 198,851.1 | 1,553.52 |
| **1,048,528 B** | **C++ Native** (`runtime_init`) | 139.666 | **153.250** | 262.041 | 313.833 | 167.971 | **5,953.4** | **11,906.26** |
| **1,048,528 B** | **Node.js N-API** (`runtime_init_external`) | 182.417 | **202.542** | 354.625 | 606.041 | 227.224 | 4,400.9 | 8,801.40 |
| **1,048,528 B** | **Python `ctypes`** (`runtime_init`) | 214.583 | **267.917** | 333.500 | 549.750 | 270.633 | 3,695.0 | 7,389.66 |

> **Overhead breakdown**: C++ Host passes `envelope->payload` directly to `runtime_reply` for zero-heap scatter/gather writes. Node.js Host crosses N-API to wrap/copy a V8 `Uint8Array` (~`0.8 µs` fixed small-packet overhead). Python `ctypes` builds `bytes`, an `Envelope` dataclass, and `from_buffer_copy` (~`3.0 µs` fixed overhead), yet still sustains **7.22 GiB/s** bidirectional throughput at `1,048,528 B`.

---

### 5. WASM `SharedArrayBuffer` Channel and `STREAM` / `EVENT` Bursts

#### 5.1 WASM `SharedArrayBuffer` Multi-Slot Channel (`WasmSabHub` + `worker_threads`)

Cross-thread echo measured in `worker_threads` with `Atomics.wait` enabled (matching browser Web Workers):

| Payload | Mode | Min (µs) | P50 (µs) | P95 (µs) | P99 (µs) | Avg (µs) | QPS (ops/s) | Total Bidir (MiB/s) |
| ---: | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **64 B** | `sendSync` (Dekker `Atomics.wait`) | 1.375 | **2.667** | 7.583 | 26.625 | 3.931 | **254,403.8** | 31.06 |
| **64 B** | `sendAsync` (`Atomics.waitAsync`) | 2.750 | **4.375** | 14.750 | 28.791 | 7.094 | 140,971.4 | 17.21 |
| **1 KiB** | `sendSync` | 1.666 | **2.917** | 11.083 | 25.250 | 4.608 | **216,995.6** | 423.82 |
| **1 KiB** | `sendAsync` | 3.625 | **4.334** | 21.208 | 41.208 | 7.726 | 129,431.7 | 252.80 |
| **64 KiB** | `sendSync` | 19.916 | **27.542** | 52.875 | 97.333 | 33.729 | 29,648.0 | 3,706.00 |
| **64 KiB** | `sendAsync` | 21.417 | **28.584** | 44.667 | 108.333 | 32.660 | **30,618.4** | 3,827.30 |
| **256 KiB** | `sendSync` | 63.166 | **83.167** | 135.500 | 295.000 | 97.346 | 10,272.7 | 5,136.33 |
| **256 KiB** | `sendAsync` | 67.500 | **81.042** | 152.750 | 388.500 | 91.429 | **10,937.5** | 5,468.73 |
| **1,048,528 B** | `sendSync` | 221.667 | **255.042** | 393.250 | 632.125 | 279.769 | 3,574.4 | 7,148.47 |
| **1,048,528 B** | `sendAsync` | 229.625 | **254.709** | 379.750 | 834.500 | 276.476 | **3,617.0** | **7,233.67** |
| **4 MiB** (chunked) | `sendSync` | 1,246.083 | **1,559.292** | 2,211.959 | 2,442.750 | 1,613.482 | 619.8 | 4,958.22 |
| **4 MiB** (chunked) | `sendAsync` | 1,252.917 | **1,333.833** | 2,307.583 | 2,619.041 | 1,567.677 | **637.9** | **5,103.09** |

Single-thread `WasmSabChannel.pump()` baseline: `64 B` P50 **0.250 µs** (**3,853,448 frames/s**), `64 KiB` P50 **5.917 µs** (**9,487.35 MiB/s**).

#### 5.2 `STREAM` and `EVENT` Burst Push Throughput (Fast Track Shared Memory)

| Semantics | Frames × Payload | Total Payload | Total Time (ms) | Rate (frames/s or events/s) | Bandwidth (MiB/s) |
| :--- | :--- | ---: | ---: | ---: | ---: |
| `STREAM` (`OPEN` → `FRAME` → `END`) | `10,000 × 64 B` | 625.0 KiB | **5.34** | **1,873,989.9** | 114.38 |
| `STREAM` (`OPEN` → `FRAME` → `END`) | `200 × 64 KiB` | 12.5 MiB | 516.26 | 387.4 | 24.21 |
| `EVENT` (`OPEN` subscribe → burst) | `10,000 × 64 B` | 625.0 KiB | 10,460.97 | 955.9 | 0.06 |
| `EVENT` (`OPEN` subscribe → burst) | `800 × 16 KiB` | 12.5 MiB | **9.08** | **88,073.8** | **1,376.15** |

> **Note**: When invoking `runtime_stream` / `runtime_event` hundreds or thousands of times synchronously inside a single `onTask` callback, `FSharedMemoryTransport` uses **single-slot direct write + non-blocking FIFO backlog queue** (no fixed byte cap, avoiding retry state machines in business code). Queued frames drain one per `poll()` when the slot is busy. When burst rate outpaces client consumption, backlog drains on scheduled/wake polls; when balanced (`64 B` `STREAM` at 5.34 ms / 1.87M frames/s and `16 KiB` `EVENT` at 9.08 ms / 1.38 GiB/s), throughput approaches 2M frames/s and >1.3 GiB/s.

---

## Current Implementation and Build Verification

### Transport and Scheduling

1. **128-byte cache-line isolation and 16-byte payload alignment** ([native-layout.h](common/shared-memory/native-layout.h)):
   `request`, `reply`, `requestWaiting`, and `replyWaiting` are each aligned to 128 B to minimize false sharing. `ChunkSlot::data` is aligned to 16 B, keeping the payload after the 48-byte header 16 B aligned as well.
2. **Fast-channel idle wait and wakeup** ([host-fast-channel.cpp](host/src/connect-manager/host-fast-channel/host-fast-channel.cpp)):
   Brief spinning handles bursts. Before sleeping, the peer arms notifications and re-checks the slot to prevent lost wakeups. Idle overhead remains near zero — see [Idle and Paced Workloads](#idle-and-paced-workloads).
3. **Zero-allocation scatter-gather hot path (`sendInlineSyncFast` + `sendRequestSyncFast` + `sendParts` + `DirectConsumed`)**:
   Client `sendRequestSync` avoids JS-side 48-byte header framing and intermediate payload copies: small payloads (`<= 4,080 B`) write directly into the pre-registered request slot (`sendInlineSyncFast`, 4 integer SMI arguments), while larger payloads use scatter-gather two-part writes (`sendRequestSyncFast`) and copy replies straight from the shared-memory slot into `destBuf` or `replyBuf` without intermediate `std::vector` allocations. Host-side dispatch pairs an 8-slot inline inbound reply cache and single-client cache with non-atomic main-thread listener guards.
4. **Single-slot writes and cross-slot fragmentation**:
   Native shared memory checks fragmentation against full frame length (`48 + payloadLen`). Frames up to 1 MiB write in one slot; larger frames fragment and reassemble on the peer up to the 64 MiB maximum.

### Release Build and End-to-End Verification

> Note: Local microbenchmark harness scripts (kept under ignored `build/bench/`) are not distributed with the runtime. Use the standard Release build and integration suites below to verify all transports (native shared memory, WebSocket, multi-language bindings, and WASM SAB).

```bash
# 1. Build Release native libs and both Node-API addons and run CTest (add --config Release / -C Release on multi-config generators such as Windows)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
  -DRAPIDLINK_BUILD_HOST=ON -DRAPIDLINK_BUILD_HOST_NODE=ON -DRAPIDLINK_BUILD_CLIENT_NODE=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure

# 2. Run TypeScript codec, host, and cross-process/WASM end-to-end integration tests
npm --prefix envelope/typescript test
npm --prefix host/typescript test
npm --prefix client/typescript run test:integration
```
