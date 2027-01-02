English | [简体中文](./README.zh-CN.md)

# RapidLink

[Changelog](CHANGELOG.md) · [Benchmarks](BENCHMARK.md)

`RapidLink` is a **self-contained, serialization-agnostic** high-performance binary-envelope communication runtime for cross-language, cross-process, web, and WebAssembly applications. It is designed for desktop CAD / CAE / DCC engines, multi-process plugin microservices, and browser / WebAssembly collaborative tools.

---

## Design Philosophy: "In-Process-Like Plugins" Under Cross-Process Isolation

`RapidLink` is a **lightweight communication runtime SDK** that hosts can integrate easily, rather than a heavy plugin platform bundled with business rules, process supervision, or document transactions. For desktop CAx / industrial applications, it adopts an **AutoCAD ObjectARX-inspired mental model** — **preserving cross-language integration and crash isolation for external plugins while mimicking the direct-call experience of in-process plugins**:

### 1. Runtime Responsibilities
- **Handled by RapidLink**: local host discovery, Envelope v1 encoding/decoding, sync/async/stream/event dispatch, shared-memory fast-track acceleration and fallback, automatic error replies for uncaught exceptions, internal resource cleanup on peer crash or disconnect, and `onClose` notifications.
- **Handled by your application (business & governance)**: payload serialization format, plugin process launch/supervision/restart policies, permissions and session governance, geometry/document handle lifetimes, Undo/Redo, and document transaction boundaries.

### 2. ObjectARX-Style In-Process Execution Semantics
- **No mandatory timeout on native business calls**. Long-running geometry computations can run as long as needed. Normal replies, error replies, cancellations, disconnects, or destruction settle each waiter at most once. If the peer stays connected and neither replies nor cancels, the call continues waiting.
- **Fast-channel fault handling**. Handshake-phase upgrade failures fall back to WebSocket. Once active, unrecoverable version or frame-length errors close that connection and settle pending waits; the runtime never replays CAD commands that may already have executed. Other connections keep running.
- **Main-thread ownership and bidirectional nested re-entrancy**: Blocking the host main thread during plugin command execution and large transfers matches in-process plugin expectations. With main-thread-safe nested synchronous waits (`runtime_sync_*` / `sendRequestSync`) and `isInSyncWait()` / `isWaitingSync()` state checks, a plugin can synchronously read or write host state while the host is synchronously waiting for that plugin to return, forming a call stack identical to in-process callbacks.
- **Backpressure and queueing**. Each native shared-memory slot carries up to 1 MiB and frames up to 64 MiB. While the host waits to write a large frame, it drains inbound data from the peer and dispatches it in order after returning from send. Outbound and deferred queues have no hard byte cap, so sustained production faster than consumption increases memory usage.

### 3. Crash Isolation, Single Completion, and Exception Propagation
- **Disconnect notifications and call unwinding**. When a plugin disconnects, the host immediately stops sending and releases that connection's sync waits. Once the sync stack unwinds, the host delivers matched async replies first, notifies pending requests of failure, cleans up subscriptions, and emits `onClose(clientId)`. `clientInfo(clientId)` remains valid during those callbacks and is removed after `onClose` returns. Sync calls unwind with failure in nesting order — for example in `A → B → A`, if A disconnects, inner A fails first and outer A fails only after B finishes. Hosts may also call `runtime_close_client(clientId)` from a watchdog or UI thread to disconnect one client and unblock a synchronously waiting main thread.
- **Client close and destroy**. On normal disconnect or `adapter.close()`, matched replies and failure callbacks for pending requests fire before `onClose`. Explicit `destroy()` settles undelivered dedicated callbacks and async requests once with `null` before returning. Promise `then` and `await` continuations still run on the JS microtask queue.
- **Single-reply guarantee and explicit error propagation**: Inbound requests/streams/events expecting a reply are keyed by `(clientId, id, seq)` for strict single completion. Uncaught synchronous exceptions in listeners and rejected JS Promises are converted automatically to `RESPONSE | ERROR` (`0x04`) and returned to the caller so peers never hang forever under no-timeout semantics.
- **Single-frame limit** is 64 MiB; subtracting the 48-byte header leaves up to 67,108,816 payload bytes. Shared memory, WebSocket, and browser sync XHR all enforce this limit. Sync XHR uploads complete frames in batches of up to 64 MiB each.

---

## Why RapidLink

### 1. Fixed 48-Byte Envelope v1 Header and Opaque Payloads

[Envelope](envelope/README.md) ships standalone C++, C#, Python, and TypeScript implementations. Native Host and Client statically link the C++ codec. Applications using the SDKs never construct or parse headers manually.
- **Fully opaque payloads**: Zero coupling to `rapidbuf`, FlatBuffers, or Protobuf. Payloads are arbitrary byte slices carrying any serialization format or raw geometry, point-cloud, or image buffers.
- **Fixed 48-byte header**. RapidLink supports Envelope v1 only. The little-endian, 8-byte-aligned header begins with `uint32` version `1`. Fields can be read directly by offset, and `envelope_encode_header` / `writeEnvelopeHeader` write headers straight into preallocated buffers.
- **Message types and control bits**. Five message types (`REQUEST`, `RESPONSE`, `STREAM`, `CANCEL`, `EVENT`) combine with `OPEN`, `END`, `EXPECT_REPLY`, `ERROR`, and `SYNC`. Clients allocate odd IDs; hosts allocate even IDs.
- **Zero business `flag` overhead**: `0xFFFF0000..0xFFFFFFFF` is reserved for internal control tasks (declared one-class-per-task under `protocol/core/` and `task/core/` using standard UTF-8 JSON), leaving `0x00000000..0xFFFEFFFF` entirely free for business code.

### 2. Adaptive Acceleration Across Native IPC, Web, and WASM
- **Native Fast Track shared memory**. After completing the WebSocket handshake, native clients automatically negotiate an upgrade to a dedicated shared-memory channel. The [native layout](common/shared-memory/native-layout.h) allocates one 1 MiB request slot and one 1 MiB reply slot aligned to 128-byte cache lines. Frames with up to 1,048,528 payload bytes fit in a single slot; larger frames are fragmented. The host sleeps on an OS event when idle, and clients notify the host when releasing a reply slot while backlogged. If shared memory is unavailable, WebSocket stays active.
- **WASM multi-slot transport**. Virtual ports start at `100001`. `SharedArrayBuffer` supports 1 to 32 clients with synchronous Worker waits. When shared memory is unavailable, configure `isSab: false` in the host bootstrap script and pass a `createChannel` factory to `registerLocalHost` to bridge `postMessage`.
- **Dual entry conditional exports**: `@rapidlink/client` exposes one API through `"import"` (Node.js / Electron native loader preferred) and `"browser"` (**zero `node:*` imports**, same-port HTTP discovery + WebSocket + WASM SAB). `RuntimeClient` discovers hosts and registers instances; plugins exchange messages via per-connection [RuntimeAdapter](client/typescript/README.md#using-runtimeadapter-per-connection). ID-based `ChannelClient` lives in `@rapidlink/client/advanced`.

### 3. Main-Thread Nested Sync Calls and Async Replies

- **Sync calls follow the call stack**. While CAD is synchronously calling A, A may call back synchronously. If CAD calls B synchronously while handling A's request, B's re-entry runs to completion before A resumes. Unrelated async requests on other connections are deferred; unrelated sync requests receive `Busy`.
- **64-level sync nesting limit**. Host and client JS threads track depth independently. A 65th request fails before sending while existing calls keep unwinding cleanly. Normal fast-channel dispatch uses a 200 µs idle probe window and checks a 2 ms batch budget without preempting callbacks or adding sync call timeouts.
- **Parent calls resume in arrival order**. If A updates color and then queries while B is running, resuming A dispatches the update before the query. If A replies early, the host processes earlier frames belonging to that layer before delivering A's reply. Newly triggered sync calls inside handlers still take priority.
- **Async requests and callbacks**. Multiple async requests may stay in flight during normal dispatch. Independent async requests submitted inside sync waits, handlers, or async completion callbacks are registered immediately and sent after normal dispatch resumes. Replies still match immediately by `(clientId, id, seq)`, and completion callbacks / `onReply` run in arrival order after unwinding. One-way messages send immediately; sync and one-way frames on the same stream or subscription flush preceding frames they depend on.
- **Cancellation and replies**. Canceling a parent sync call still waits for child calls to exit. Canceling an async request immediately revokes the waiter and queued send, delivering `null` to dedicated callbacks during normal dispatch. The host routes only callback-less matched async replies to `onReply`. Cancellation never forcibly aborts remote code.
- **Cross-plugin callbacks**. In `AutoCAD → Plugin X → Revit → Plugin Y → AutoCAD`, as long as every hop is a direct sync call, AutoCAD waiting on X accepts Y's same-chain callback. If Revit awaits before synchronously calling Y, Y receives `Busy` when calling back into AutoCAD while X is still active. Replies and cancels remain scoped to each original connection and task ID.
- **Automatic sync marking**. When both peers support `syncFlag`, independent async requests arriving during a sync wait are deferred even if already in flight. Same-chain sync re-entry is allowed, and one-way messages follow normal rules. Sync steps on the same stream or subscription may flush preceding frames first. Business code uses unchanged APIs and callback control bits.
- **Causality chains**. The runtime generates a non-zero 64-bit `causalityId` per independent call. Direct sync calls inside handlers propagate it across hosts. Async requests and JS calls after `await` start new chains. Independent sync requests arriving during a wait receive `RESPONSE | ERROR` with payload `Busy` before reaching business code. No automatic retries or transaction isolation are applied across independent calls.
- **Two host event-loop modes**:
  - `runtime_init` (default): integrates with the native main loop (Windows `HWND_MESSAGE` / macOS CFRunLoop);
  - `runtime_init_external`: deduplicated cross-thread `onWakeup` notifications + main-thread `runtime_poll()` draining (ideal for Node.js `uv_async_t`, game/CAD frame loops, and single-threaded WASM).

### 4. Zero-Side-Effect Discovery and Kernel-Level Crash Cleanup
- **Native host port selection and WS/HTTP multiplexing**. At startup, reads the live host registry, skips registered ports starting at `12500`, and tries up to 30 candidate ports. Each host serves WebSocket and HTTP on one port, reserving `GET /.rapidlink/v1/hosts`, `GET /.rapidlink/v1/info` (discovery), and `POST /.rapidlink/v1/wheel` (browser sync long-polling) while leaving all other HTTP routes open.
- **Local host registry and discovery**:
  - The [host writer](host/src/host-manager/host-registry-writer.h) creates registry files, holds liveness locks, and unregisters on exit. Host and native client share the [registry reader](common/host-registry/host-registry-reader.h) and [record format](common/host-registry/host-record.h) for enumeration, stale-file cleanup, and sorting.
  - Registry write failures do not abort host startup. The host retries up to twice on its main loop (100 ms and 500 ms). During `listHosts()` or `GET /.rapidlink/v1/hosts`, a missing self record is injected from memory while attempting recovery.
  - Native clients enumerate registry files only. If the registry directory stays unwritable, HTTP discovery can still see the host, while native clients wait until file creation recovers. On Windows, records whose content lock is busy are skipped for that scan.
  - Lock file paths are isolated per platform and user: Windows `%TEMP%\rapidlink\hosts\<pid>-<port>.json`, Linux `$XDG_RUNTIME_DIR/rapidlink/hosts/<pid>-<port>.json`, macOS/POSIX `<TMPDIR|/tmp>/rapidlink-<uid>/hosts/<pid>-<port>.json` (overridable via `RAPIDLINK_RUNTIME_DIR`).
  - Native processes use POSIX `flock` / Windows `LockFileEx` for microsecond zero-network-probe discovery and `listHosts()` without console errors or spurious `onOpen` callbacks. After a crash (`SIGKILL`), the OS releases the lock automatically and the next scan cleans up stale files.
- **Host and client metadata**. Hosts declare product type via `hostType` and assign a per-connection `clientId`. Both sides may attach up to 256 KiB of opaque `metadata`; higher-level SDKs define conventions for versions, plugin IDs, and capabilities.
- **Interfaces and wire representation**. C structs use `metadataSize` for byte length; handshake and discovery JSON use `metadata` and `metadataEncoding` (`utf8` or `base64`).

### 5. C ABI v1 and Language Bindings
- Host and Client share C ABI v1 over Envelope v1. Plugins choose wait semantics via `task`, `taskSync`, and `taskAsync`; SDKs handle versions, sync flags, and causality chains automatically.
- `runtime_envelope_t` is a standalone business struct exposing `type`, `ctrl`, `id`, `seq`, `flag`, `payloadLen`, and `payload`. The 48-byte layout below applies solely to the wire protocol. See [Host Business Messages](host/README.md#business-messages) and [Client Call Examples](client/typescript/README.md#business-calls).
- The [Host C API](host/include/runtime-sdk.h) uses `runtime_*` and the [Client C API](client/include/client-sdk.h) uses `rl_client_*`. Both shared libraries compile the same task-dispatch sources independently and deploy separately. Their `loader/c` and `loader/cpp` headers support C99 and C++98/03.
- C++, Python, C#, and Node.js all use `RuntimeAdapter` to exchange requests, streams, events, replies, and cancels on a connection. Hosts listen and manage subscriptions; Clients discover, connect, and subscribe. Connection IDs are local and may differ between ends.
- Synchronous tasks use `taskSync`. Callers may supply a reusable receive buffer; when large enough it is reused, otherwise a standalone reply is returned and the request executes only once. Process previous results before reuse and give each nested layer its own output buffer. See [Native Integration](client/README.md#native-integration).

### 6. Vendored Native Dependencies
- `3rdparty/` bundles `asio`, `websocketpp`, `rapidjson`, `nanotime`, and utility headers so the repository builds immediately after cloning.

---

## Protocol Architecture and Capability Matrix

### 48-Byte Envelope v1 Header and Control Tasks

| Offset | Bytes | Field | Type | Description |
| :--- | :--- | :--- | :--- | :--- |
| `0` | `4` | `version` | `uint32` | Protocol version (`1` for v1) |
| `4` | `2` | `type` | `uint16` | Category: `1=Request`, `2=Response`, `3=Stream`, `4=Event`, `5=Cancel` |
| `6` | `2` | `ctrl` | `uint16` | `0x0001=Open`, `0x0002=End`, `0x0004=Error`, `0x0008=Sync`, `0x0010=ExpectReply` |
| `8` | `8` | `id` | `uint64` | Unique task/stream/event ID (odd for client, even for host) |
| `16` | `8` | `seq` | `uint64` | Stream/event frame sequence (`0` for unary requests; echoed on replies) |
| `24` | `8` | `causalityId` | `uint64` | Call chain ID managed automatically by the runtime |
| `32` | `8` | `reserved` | `uint64` | Reserved; zeroed by the runtime on send |
| `40` | `4` | `flag` | `uint32` | Business flag (`0..0xFFFEFFFF` free; `0xFFFF0000+` reserved) |
| `44` | `4` | `payloadLen` | `uint32` | Byte length of the opaque payload immediately following the header |

Handshakes, tasks, and replies all share the same Envelope v1 header. The payload starts at offset `48`, for a total frame length of `48 + payloadLen` bytes. The `payload` pointer inside `envelope_t` is in-process only.

`InitHost` and `InitClient` advertise `"syncFlag": true` in handshake JSON. When both ends advertise support, sync requests, stream frames, and events carry `ExpectReply | Sync`, while async calls expecting a reply carry `ExpectReply`. Replies and cancels never carry `Sync`. If either end omits `syncFlag`, legacy re-entrancy behavior is preserved.

Internal reserved control tasks (UTF-8 JSON payloads): `InitHost` (`0xFFFF0001`), `InitClient` (`0xFFFF0002`), `QueryHostInfo` (`0xFFFF0003`), `CreateFastChannel` (`0xFFFF0005`), and `CloseFastChannel` (`0xFFFF0006`).

### Multi-Language / Multi-Environment Matrix

| Role | Environment / Language | Discovery | Transport | Synchronous Blocking Wait |
| :--- | :--- | :--- | :--- | :--- |
| **Host** | C / C++ / C# / Python / Node.js (`@rapidlink/host`) | OS file-locked registry + same-port HTTP | WebSocket + Fast Track shared memory | Supported (`runtime_sync_*`) |
| **Host** | Emscripten WASM Worker (`@rapidlink/host/wasm`) | Main-thread virtual registry (`100001+`) | `SharedArrayBuffer` multi-slot or caller `postMessage` channel | Non-blocking poll on host side |
| **Client** | C / C++ / C# / Python | Local host registry or explicit port | WebSocket + Fast Track shared memory | Supported (`rl_client_sync_*`) |
| **Client** | Node.js & Electron (`@rapidlink/client`, C++17 N-API core) | OS file-locked registry (zero probes) + local WASM merge | Fast Track shared memory (WS fallback) + WASM SAB | Supported (`sendSync` / `sendRequestSync`) |
| **Client** | Modern browsers / Web Workers (`@rapidlink/client` `browser`) | HTTP host list via `12500..12529` (may include higher ports) + local WASM merge | WebSocket + same-port HTTP long-poll + WASM SAB | Supported (HTTP long-poll for native hosts; SAB inside Workers) |

---

## Performance Overview

Cross-process shared-memory synchronous echo between two Node.js processes using the current 48-byte Envelope v1 header on **Apple M4** (macOS ARM64) and **Intel Core i7-14700KF** (Windows x64) — see [measurement method and per-round data](BENCHMARK.md#synchronous-echo-retest):

- **macOS ARM64 · Apple M4** (10-core, 16 GiB, Node.js v24.22.1): 64 B at **1.276 µs**, max single-slot payload 1,048,528 B at **147.288 µs**, two-chunk boundary 1,048,529 B at **2,212.281 µs**, 4 MiB at **8,323.472 µs**.
- **Windows x64 · Intel Core i7-14700KF** (20C/28T, 32 GiB DDR5-6400, Node.js v22.22.3): 64 B at **1.340 µs**, 1,048,528 B at **218.450 µs**, 1,048,529 B at **2,295.400 µs**, 4 MiB at **8,492.600 µs**.

### Windows x64 Fast-Channel Benchmarks (Intel Core i7-14700KF)

Measured on Intel Core i7-14700KF (20C/28T: 8 P-cores + 12 E-cores, up to 5.60 GHz P-core boost, 32 GiB DDR5-6400), Windows 11 Pro 26H2 x64 (Build `26300.10251`, High Performance power plan), 48-byte Envelope v1 header, MSVC 14.44 Release C++ Host, and Node.js v22.22.3 Client. All rows below use 64 B payloads (`timeBeginPeriod(1)` enabled on Client for paced and wait scenarios).

| Workload | Ops / sec | P50 (µs) | Host CPU | Client CPU |
| --- | ---: | ---: | ---: | ---: |
| Single connection idle (15 s) | — | — | 0.0002% | 0.0018% |
| Plain sync, 60 Hz | 60 | 57.300 | 0.82% | 0.96% |
| Nested sync, 60 Hz | 60 | 94.100 | 1.08% | 1.21% |
| Nested sync, 100 Hz | 100 | 93.400 | 1.81% | 1.92% |
| Nested sync, 60 Hz burst of 20 | 1,200 | 17.800 | 3.48% | 4.26% |
| Nested sync, 60 Hz with ~1 ms callback wait | 60 | 1,188.500 | 3.86% | 2.64% |
| Plain sync sustained | 2,217,991 | 0.410 | 99.06% | 100.36% |
| Serial async sustained | 564,107 | 1.610 | 97.89% | 106.06% |
| Nested sync sustained | 62,828 | 14.800 | 94.61% | 118.21% |

In 20-call bursts, the first nested chain had a P50 of 96.500 µs and the remaining 19 had 17.400 µs. Using a high-resolution waitable timer (`CreateWaitableTimerExW`), the host main-thread 16 ms timer fired 155, 156, and 155 times across three 2.5 s sustained sync rounds, with a max gap of 18.640 ms (0 gaps over 33 ms). See the [full Windows x64 report](BENCHMARK.md#2027-01-01-windows-x64-fast-channel-benchmarks) and [per-round CSV](docs/benchmarks/2027-01-01-windows-x64.csv).

### macOS ARM64 Fast-Channel Benchmarks (Apple M4)

Measured on Apple M4 (10-core, 16 GiB), macOS 26.6.2 arm64, using the 48-byte Envelope v1 header, standalone C++ Release Host, and Node.js v24.22.1 Client over local shared memory. All rows use 64 B payloads.

One nested call executes three sync requests along `Client → Host → Client → Host` and counts once when every layer returns. P50 spans outermost entry to final return. **100% CPU represents one logical core**, summed across all threads of each process.

| Workload | Ops / sec | P50 (µs) | Host CPU | Client CPU |
| --- | ---: | ---: | ---: | ---: |
| Single connection idle (15 s) | — | — | 0.0002% | 0.0040% |
| Plain sync, 60 Hz | 60 | 114.625 | 1.66% | 1.74% |
| Nested sync, 60 Hz | 60 | 230.375 | 2.30% | 2.42% |
| Nested sync, 100 Hz | 100 | 194.041 | 3.55% | 3.33% |
| Nested sync, 60 Hz burst of 20 | 1,200 | 16.750 | 4.35% | 5.48% |
| Nested sync, 60 Hz with ~1 ms callback wait | 60 | 1,521.875 | 5.17% | 2.73% |
| Plain sync sustained | 2,601,053 | 0.417 | 99.80% | 100.63% |
| Serial async sustained | 814,060 | 1.167 | 98.95% | 109.99% |
| Nested sync sustained | 249,549 | 3.250 | 99.05% | 195.19% |

In 20-call bursts, the first nested chain had a P50 of 207.416 µs and the remaining 19 had 16.583 µs. Use single-call paced rows when estimating occasional interactions. Under sustained sync load, the Host main-thread 16 ms timer recovered from 2, 3, and 0 ticks before the fix to 156 ticks per 2.5 s window afterward. This metric reflects main-loop scheduling opportunities only; real commercial CAD input, redraw, and CPU load must be validated separately.

See [full benchmark and CPU data](BENCHMARK.md), [main-thread responsiveness and delayed replies](BENCHMARK.md#nested-waits-and-main-thread-responsiveness), the [Windows per-round CSV](docs/benchmarks/2027-01-01-windows-x64.csv), and the [macOS per-round CSV](docs/benchmarks/2026-12-30.csv).

---

## Directory Layout

```text
rapidlink/
├── CMakeLists.txt                   # Top-level standalone CMake aggregator
├── BENCHMARK.md                     # Full-stack performance benchmark report
├── LICENSE                          # Apache-2.0 license
├── 3rdparty/                        # Vendored headers (asio, websocketpp, rapidjson, nanotime, utils)
├── common/
│   ├── protocol/                    # Control protocol, structs, and C++ connection adapter
│   ├── task/                        # Sync call stack, async replies, streams, events, cancel
│   ├── dispatch/                    # Listener snapshots, external wakeup, C# / Python shared code
│   ├── shared-memory/               # Shared-memory layout
│   └── host-registry/               # Host records, enumeration, and snapshots
├── envelope/                        # Standalone Envelope v1 codec
│   ├── include/                     # Public C++ header
│   ├── src/
│   ├── csharp/
│   ├── python/
│   ├── typescript/
│   └── tests/fixtures/              # Shared wire-format fixtures for all four languages
├── host/
│   ├── include/
│   ├── loader/
│   ├── src/
│   ├── csharp/
│   ├── python/
│   └── typescript/
└── client/
    ├── include/
    ├── loader/
    ├── src/
    ├── csharp/
    ├── python/
    └── typescript/
```

---

## Standalone Builds and Testing

### Using npm at the Repository Root

Requires CMake 3.21+ and a native C/C++ toolchain. Regular CI runs on Node.js 24, while Windows x86 candidates build and verify on 32-bit Node.js 22. Run `npm run setup` first to install TypeScript dependencies for Envelope, Host, and Client from their lockfiles. If Node headers or Windows import libs are missing, run `npm run setup:headers` or point `NODE_HEADER_ROOT` at an existing `node-gyp` cache.

| Command | Purpose |
| --- | --- |
| `npm run build` | Builds the current architecture's Release native SDK, both Node addons, and all three TypeScript packages |
| `npm run build:macos` | Builds arm64 and x64 native artifacts on macOS, then builds TypeScript packages |
| `npm run build:windows` | Builds x64 and x86 on Windows with VS 2022 (`x64/node.lib` and `ia32/node.lib` required), then builds TypeScript packages |
| `npm run build:windows:arm64` | Builds the Windows ARM64 SDK, both addons, and TypeScript packages separately |
| `npm run build:linux` | Builds Linux x64 and ARM64 SDKs and both addons from macOS, Windows, or Linux, then builds TypeScript packages once |
| `npm run native:linux:x64`, `npm run native:linux:arm64` | Builds a single Linux architecture (use `npm run native:linux:x86` separately for 32-bit x86) |
| `npm run build:native`, `npm run build:native:debug` | Compiles only native libraries and addons for the current architecture (Release or Debug) |
| `npm run build:typescript` | Compiles TypeScript only (or individually via `build:envelope`, `build:host`, `build:client`) |
| `npm test` | Builds and runs native CTest, all three TypeScript test suites, and local-vs-npm Envelope interop tests |
| `npm run pack:check` | Checks versions, entry points, type declarations, licenses, and native manifests for all three npm packages |
| `npm run test:pack` | Installs and tests the real Envelope, Host, and Client npm tarballs in isolated temp directories |

Native SDKs install to `dist/<os>-<arch>/` (with `-debug` suffix for Debug). Release addons sync into Host and Client `typescript/prebuilds/`; TypeScript outputs live in each package's `typescript/dist/`. Native builds default to 4 parallel jobs (override with `CMAKE_BUILD_PARALLEL_LEVEL`).

#### Cross-Compiling Linux

Native Linux builds use the system compiler. Cross-OS or cross-architecture builds use [Zig](https://ziglang.org/download/) (verified with 0.16.0); add `zig` to `PATH` or set `ZIG` to its full path. macOS and Linux use Make; Windows requires [Ninja](https://ninja-build.org/) in `PATH`. Node headers come from the build machine, and compiling Linux targets on Windows requires no `node.lib`.

Cross-compiles target glibc Linux capped at glibc 2.17 symbol versions (Node itself has its own system requirements). musl environments such as Alpine require separate builds. Linux x86 requires 32-bit Node and is excluded from defaults. To build a single addon, run the same `native:linux:*` script inside `host/typescript` or `client/typescript`.

#### Windows ARM64

Both Host and Client npm packages bundle a Windows ARM64 addon. When running ARM64 Node.js or Electron, the loader selects it automatically.

To build from source on Windows x64 or ARM64, install the Visual Studio C++ ARM64 build tools and Windows SDK. The build script automatically detects supported CMake generators and Visual Studio toolsets on the machine. Run from the repository root:

```powershell
npm run setup:headers -- --arch=arm64
npm run build:windows:arm64
```

When setting `NODE_HEADER_ROOT` manually, include `include/node/node_api.h` and `arm64/node.lib`. To build native binaries only, run `npm run native:windows:arm64`. ARM64 has its own script while `build:windows` continues targeting x64 and x86. Addons match the Node or Electron **process** architecture — x64 processes on Windows ARM load the x64 addon.

### 1. Native Libraries and C / C++ / Python Tests

Top-level and standalone `host/` or `client/` builds pull in [`RapidLink::Common`](common/README.md) automatically. `RapidLink::Tasks` compiles dispatch sources directly into each runtime, so no extra shared library is needed at deployment. Standalone `envelope/` has zero dependency on `common/`.

Top-level `CMakeLists.txt` options:
- `RAPIDLINK_BUILD_HOST` (default `ON`): builds `RapidLink::Host` shared library and C/C++/Python/C# tests
- `RAPIDLINK_BUILD_HOST_NODE` (default `OFF`): builds `@rapidlink/host` Node-API addon `runtime_node`
- `RAPIDLINK_BUILD_CLIENT` (default `ON`): builds standalone `RapidLink::Client` shared library (skipped on Emscripten)
- `RAPIDLINK_BUILD_CLIENT_NODE` (default `OFF`): builds `@rapidlink/client` Node-API addon `node_native`
- `BUILD_TESTING` (default `ON`): enables CTest unit tests

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
cmake --install build --prefix ./dist/local
```

To build both Node-API addons at the same time (auto-synced into each `typescript/prebuilds/`):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DRAPIDLINK_BUILD_HOST_NODE=ON -DRAPIDLINK_BUILD_CLIENT_NODE=ON
cmake --build build --parallel
```

Initial Host and Client npm packages each bundle seven native addons: macOS and Linux (x64, ARM64) plus Windows (x64, x86, ARM64). Loaders pick the file matching the Node.js or Electron process architecture.

The repository keeps `typescript/prebuilds/` for local development. The manually triggered [npm candidates workflow](.github/workflows/npm-candidates.yml) excludes prebuilt files on checkout, uploads only freshly built Host and Client addons per architecture, and distributes one unified archive set across all seven target environments for installation testing without publishing to npm.

Local `npm run pack:check` checks availability for the current platform by default. Setting `RAPIDLINK_PACKAGE_TARGETS` requires exact parity with the packaged platform list, failing on missing or extra targets, version mismatches, bad filenames, or wrong binary architectures.

Both `npm run pack:release` and Host/Client `prepublishOnly` require an explicit target list. The commands below match the seven platform/architecture combinations in the repository (use the absolute output directory printed by the pack command when testing archives):

```sh
export RAPIDLINK_PACKAGE_TARGETS=macos-arm64,macos-x64,linux-x64,linux-arm64,win-x64,win-x86,win-arm64
npm run pack:check
npm run pack:release
RAPIDLINK_TEST_PACKAGES=/path/to/build/npm-candidate-xxxxxx npm run test:pack
```

Host and Client packages ship `LICENSE` and `THIRD-PARTY-NOTICES.txt` at their root. JavaScript artifacts include source maps (`node --enable-source-maps` maps back to TypeScript).

Native code follows `clang-format` 23.1.8. Install `python -m pip install clang-format==23.1.8`, then run `python scripts/format-native.py` to check (or `--write` to format owned sources). After installing both SDKs, run `python -I scripts/check-install.py ./dist/local` to verify installed documentation links and Python loading.

For standalone Envelope Python and .NET packaging, see [Envelope Package Checks](envelope/README.md#standalone-package-checks).

After installation, keep the relative layout between `include/` and `loader/`. Deploy `_rapidlink_runtime.py` alongside whichever Python binding you use. C# projects compile one copy of `RuntimeEndpoint.cs` plus `RuntimeSdk.cs` or `RapidLinkClient.cs` as needed (shared source lives in `common/dispatch/`). Modern .NET uses `NativeLibrary`; legacy .NET Framework uses Windows DLL loading.

Dual-end tests include `rapidlink.native-client`, architecture-matched Python tests, and optional .NET 8 tests (auto-enabled when CMake detects the .NET 8 SDK).

Top-level CTest `rapidlink.transport` exercises real native shared memory, covering WebSocket batch ordering, multi-frame re-entry in a single slot, version errors, and ordered delivery of 4,096 consecutive frames after pausing reads. On multi-config generators such as Windows Visual Studio, pass `--config Release` to `cmake --build` and `-C Release` to `ctest`.

### 2. TypeScript Package Build and End-to-End Tests

Client depends on `@rapidlink/envelope@^1.2.0` (locked at `1.2.0`). CI runs `node --test tests/envelope-interop.mjs` to verify bidirectional encoding/decoding between the published npm version and the repository source. Joint candidate verification installs all three tarballs from the same batch via `RAPIDLINK_TEST_PACKAGES`.

When updating the Envelope dependency, publish Envelope first, confirm the new version is installable from npm, then update Client's dependency manifest and lockfile, re-run integration tests and pack checks, and publish Client.

```bash
# 1. @rapidlink/host (rebuild the native addon for your platform if needed, e.g. npm --prefix host/typescript run native:macos:arm64)
npm --prefix host/typescript ci
npm --prefix host/typescript test

# 2. @rapidlink/client (rebuild the native addon for your platform if needed, e.g. npm --prefix client/typescript run native:macos:arm64)
npm --prefix client/typescript ci
npm --prefix client/typescript run test:integration
```
