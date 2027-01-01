English | [简体中文](./README.zh-CN.md)

# RapidLink Host (`host/`)

`host/` provides the native and WASM host runtimes. C uses function APIs, while C++, Node.js, Python, and C# expose `RuntimeHost` wrappers. C# shares `RuntimeEndpoint.cs` with Client.

- `include/`: Public host headers, including the pure C ABI contract `include/runtime-sdk.h` (31 business and runtime functions) and the C++ OOP wrapper `include/runtime-sdk.hpp` (supporting both static linking and dynamic loading via `runtime-sdk-cpp.h`);
- `src/`: Core implementation (same-port WebSocket + HTTP server, `FHostManager` file-locked host registry and discovery service, per-connection Fast Track shared memory channel, task/stream/event dispatch, with `src/node-binding/` isolating the `runtime_node` N-API addon);
- `loader/`: `c/` and `cpp/` dynamic loaders for toolchains that load the shared library on demand;
- `csharp/`, `python/`, `typescript/`: Parallel multi-language host bindings (`RuntimeHost` in `RuntimeSdk.cs`, `RuntimeHost` in `runtime_sdk.py`, `@rapidlink/host`, and the `./wasm` Worker host bootstrapper);
- `tests/`: C99/C++98 header layout checks across pointer widths, C/C++ dynamic loader tests, Python `ctypes` and C# end-to-end integration tests (TypeScript N-API tests live under `typescript/test/`).

## ABI v1 Conventions

Loaders verify ABI v1, Envelope v1, and all required exports at startup. Async task, stream, and event functions take a callback pointer directly; passing `NULL` routes plain replies to `onReply`.

When a synchronous call fails, result pointers, counts, and reply fields are cleared. `data` and `capacity` remain caller-owned; free any previously returned overflow buffer before reusing `out`. Python and C# version queries continue returning the values captured at load time after close. To record callback exceptions, set `on_callback_error` in Python or `CallbackError` in C#; reporters execute on the callback thread, while wakeup callbacks may arrive from background threads.

When enumerating hosts, free the returned array pointer once; strings and metadata inside elements are freed with the array.

```c
runtime_host_info_t *items = NULL;
uint32_t count = 0;
if (runtime_list_hosts(&items, &count) && items != NULL) {
    /* Use items[0] through items[count - 1] here. */
    runtime_free(items);
}
```

## Discovery and Control Protocol Design

1. **Native Host Port Selection, Same-Port WebSocket/HTTP Server, and File-Locked Registry**
   - At startup, reads the live host registry once, skips registered ports starting from `12500`, and tries up to 30 candidate ports up to `65535`. Both third-party port conflicts and concurrent bind races count toward the 30 attempts. Initialization fails if all candidates fail.
   - Browsers probe only `12500..12529`. Any host in that range can return all live hosts in the same registry directory, including hosts bound to higher ports.
   - `FWebSocketServer` routes `POST /.rapidlink/v1/wheel` to `FHttpWheelServer` for browser synchronous long-polling first, and emits `kConnect_HttpMsg` for other HTTP requests via `FHostConnectionService::handleHttpMsg`.
   - Both WebSocket single frames and HTTP request bodies allow up to 64 MiB. When a browser uploads multiple envelope batches, intermediate batches use `POST /.rapidlink/v1/wheel?more=1`; the host returns 204 immediately while preserving waiters and outbound queues. The final batch polls normally for replies.
   - `FHostManager` writes standard JSON records to a platform- and user-isolated path (Windows `%TEMP%\rapidlink\hosts\<pid>-<port>.json`, Linux `$XDG_RUNTIME_DIR/rapidlink/hosts/<pid>-<port>.json`, macOS/POSIX `<TMPDIR|/tmp>/rapidlink-<uid>/hosts/<pid>-<port>.json`, overridable via `RAPIDLINK_RUNTIME_DIR`) and holds an OS file-handle liveness lock (POSIX `flock` / Windows `LockFileEx`). It supports up to `256 KB` of custom `metadata`, self-queries (`hostInfo`), and cross-host discovery (`listHosts`).
   - `FHostManager` matches and answers only `GET /.rapidlink/v1/hosts` and `/.rapidlink/v1/info` (with `Access-Control-Allow-Private-Network: true`). Apart from those two discovery routes and `/.rapidlink/v1/wheel`, all other HTTP routes remain open for host extensions.
   - WASM Worker hosts sync `hostType` and `metadata` in real time to the main-thread virtual host registry (virtual ports `100001+`) via `globalThis.__rapidlinkOnHostMeta`.
2. **Zero-`rapidbuf` Core Protocol and Task Classes (`src/protocol/`)**:
   - Both ends share [host snapshot and metadata encoding](../common/protocol/host-info-json.h) and the [registry record format](../common/host-registry/host-record.h). [Registry file writes and lock lifetimes](src/host-manager/host-registry-writer.h) are managed by the host. Internal handshakes, host info queries, and shared-memory upgrades are declared one-class-per-task under `src/protocol/task.h` and `src/protocol/core/` (`FInitHostTask`, `FInitClientTask`, `FQueryHostInfoTask`, `FCreateFastChannelTask`, `FCloseFastChannelTask`). Payloads use standard UTF-8 JSON with control flags reserved in `0xFFFF0001..0xFFFF0006`, leaving business flags (`0..0xFFFEFFFF`) completely untouched.
   - `InitClient` must include `"protocol": "rapidlink"` and `"version": 1`; optional fields include `processId`, `metadata`, and `metadataEncoding`. Both sides advertise `syncFlag` during the handshake. Parameterless query, create, and close channel requests use `{}`.
   - Native shared-memory channels wake on demand. Request arrival, reply slot becoming writable while backlogged, and disconnects all schedule main-thread processing. Normal dispatch keeps a 200 µs idle probe window and checks a 2 ms time budget per batch, yielding to the main loop when reached and re-scheduling if requests remain. Active business callbacks are never preempted. External main loops must call `runtime_poll()` on the host main thread when woken.

## Business Messages

Business code only needs to include `runtime-sdk.h` or `runtime-sdk.hpp`. Callbacks and synchronous results deliver `runtime_envelope_t`. Requests, streams, and subscriptions are identified by `id`; replies echo the received `id` and `seq`. For cancellations, `seq=0` cancels the entire task or stream. Business control bits are `RUNTIME_CTRL_NONE`, `OPEN`, `END`, `ERROR`, and `EXPECT_REPLY` (all prefixed with `RUNTIME_CTRL_`).

```c
static void RUNTIME_SDK_CALL on_task(void *userData, uint32_t clientId,
                                     const runtime_envelope_t *message)
{
    (void)userData;
    if (message->ctrl & RUNTIME_CTRL_EXPECT_REPLY) {
        runtime_reply_options_t reply = {
            clientId, message->id, message->seq, message->payloadLen, message->payload
        };
        runtime_reply(&reply);
    }
}
```

Messages and payloads delivered to callbacks are valid only for the duration of the callback. Save the reply key and copy any payload needed later. When `runtime_is_in_sync_wait()` is true, reply or cancel within the current callback. Free standalone replies from sync streams and events with a single `runtime_free`. Query the protocol version via `runtime_envelope_version()` or connection info.

`runtime_sync_task(&options, &out)` outputs into `runtime_reply_buffer_t`. Zero-initialize `out` first, then set `out.data` and `out.capacity` when reusing a buffer. If capacity suffices, non-empty payloads are written directly into your buffer; otherwise a standalone reply is returned, the original buffer stays unchanged, and the request is executed only once. Always read from `out.reply`, and call `runtime_free` once on `out.overflow` if non-NULL. Passing `NULL` for `out` waits for completion without copying the reply. Each nested synchronous layer needs its own output buffer.

Host C ABI is v1. `runtime_envelope_t` and `runtime_event_item_t` represent in-process business messages and event subscription snapshots. The runtime reads and writes the 48-byte [Envelope v1](../envelope/README.md) header.

## Public C API (31 Functions)

```c
uint32_t           runtime_abi_version(void);
uint32_t           runtime_envelope_version(void);
runtime_sdk_bool_t runtime_init(const runtime_init_options_t *options);
runtime_sdk_bool_t runtime_init_external(const runtime_init_options_t *options, runtime_wakeup_callback_t onWakeup, void *userData);
void               runtime_destroy(void);
runtime_sdk_bool_t runtime_poll(void);
runtime_sdk_bool_t runtime_is_in_sync_wait(void);
runtime_sdk_bool_t runtime_is_fast_channel(uint32_t clientId);
runtime_sdk_bool_t runtime_host_info(runtime_host_info_t **outInfo);
runtime_sdk_bool_t runtime_list_hosts(runtime_host_info_t **outHosts, uint32_t *outCount);
runtime_sdk_bool_t runtime_client_info(uint32_t clientId, runtime_client_info_t **outInfo);
runtime_sdk_bool_t runtime_list_clients(runtime_client_info_t **outClients, uint32_t *outCount);
runtime_sdk_bool_t runtime_close_client(uint32_t clientId);

uint32_t           runtime_on(const runtime_callbacks_t *callbacks);
runtime_sdk_bool_t runtime_off(uint32_t listenerId);

uint64_t           runtime_task(const runtime_task_options_t *options);
uint64_t           runtime_async_task(const runtime_task_options_t *options, runtime_task_callback_t callback, void *userData);
runtime_sdk_bool_t runtime_sync_task(const runtime_task_options_t *options, runtime_reply_buffer_t *out);

uint64_t           runtime_stream(const runtime_stream_options_t *options);
runtime_sdk_bool_t runtime_async_stream(const runtime_stream_options_t *options, runtime_stream_callback_t callback, void *userData);
runtime_sdk_bool_t runtime_sync_stream(const runtime_stream_options_t *options, runtime_envelope_t **outReply);

uint32_t           runtime_event_count(uint32_t flag);
runtime_sdk_bool_t runtime_event_envelopes(uint32_t flag, runtime_event_item_t **outItems, uint32_t *outCount);
runtime_sdk_bool_t runtime_event(const runtime_event_options_t *options);
runtime_sdk_bool_t runtime_async_event(const runtime_event_options_t *options, runtime_event_callback_t callback, void *userData);
runtime_sdk_bool_t runtime_sync_event(const runtime_event_options_t *options, runtime_envelope_t **outReply);

runtime_sdk_bool_t runtime_reply(const runtime_reply_options_t *options);
runtime_sdk_bool_t runtime_reply_error(const runtime_reply_options_t *options);
runtime_sdk_bool_t runtime_cancel(const runtime_cancel_options_t *options);
void               runtime_free(const void *ptr);
```

## Event Subscriptions and Triggers

`onEvent` distinguishes event actions via control bits: `RUNTIME_CTRL_OPEN` registers or updates a subscription, `RUNTIME_CTRL_END` unsubscribes or signals disconnect, and all others are triggers. Test bits with masks, and reply using the received `id` and `seq` when `RUNTIME_CTRL_EXPECT_REPLY` is set.

Subscriptions are keyed by `(clientId, eventId)`. On client trigger or unsubscribe, `flag = 0` reuses the active subscription flag, while a non-zero value applies only to that frame. If no subscription exists, the incoming `flag` is preserved. Triggering does not overwrite the subscription's filter payload.

## Call Ordering

Tasks, streams, and events follow the same rules.

| Host Call | Send and Completion Semantics |
| --- | --- |
| `runtime_sync_*` | Sends immediately and blocks the current thread. Allows same-chain sync callbacks returning via other connections. Independent sync requests receive a `Busy` error reply before business execution. |
| `runtime_async_*` | May be sent concurrently during normal dispatch. Independent requests submitted inside sync waits, handlers, or completion callbacks are queued and sent once normal dispatch resumes. |
| `runtime_task`, `runtime_stream`, `runtime_event` | One-way send; no reply registered. |

A synchronous re-entrant callback must carry the non-zero causality ID (CID) at the top of the current wait stack and arrive after that frame is sent and before its reply or cancellation. SDKs propagate CIDs automatically. Even within the same call chain, a plugin may only reply to or cancel tasks on its own connection.

During a sync wait, async replies are matched by `(clientId, id, seq)` with their payloads buffered. Once the main thread resumes normal dispatch, completion callbacks and `onReply` execute in arrival order. Completion callbacks may start sync calls without allowing other completions to re-enter the current callback. External loops must keep driving `runtime_poll()`.

The host allows at most 64 concurrent nested synchronous wait frames. A 65th call fails immediately per API convention without sending. Existing calls continue unwinding cleanly. Dispatch time budgets do not cap synchronous call business duration.

When a shared-memory callback starts another synchronous call, the host checks completion after each notification round. After ~500 µs of inactivity, it arms wakeup notifications, re-checks for progress, and waits on a condition variable. Notifications wake immediately; 2 ms is only the fallback re-check interval. Business code still holds the call stack during outer sync waits. See [Nested Waits and Main-Thread Responsiveness](../BENCHMARK.md#nested-waits-and-main-thread-responsiveness).

During a sync wait, reverse requests with `ExpectReply` must be replied to or canceled before the handler returns; otherwise the Host automatically sends an error reply. If completing the current operation depends on B, call B synchronously. Inbound requests arriving during normal dispatch may still be replied to later. Sync and one-way frames on the same stream or subscription flush any queued preceding frames they depend on.

Failed submissions retain no callback. If an accepted deferred send later fails, its dedicated callback receives `NULL` (or `onCancel` fires if no dedicated callback exists). Cancellation and disconnect immediately revoke pending waits and queued sends, delivering `NULL` to dedicated callbacks during normal dispatch. Destruction synchronously clears undelivered callbacks. Streams and events can cancel a single frame by `seq`, or all frames with that ID on the connection with `seq = 0`.

On disconnect, the connection is immediately removed from `runtime_list_clients` and sends are blocked. Pending sync calls unwind in stack order. After returning to normal dispatch, the host delivers matched async replies and failure callbacks for pending requests, then emits `EVENT | END` per subscription, and finally invokes `onClose`. `runtime_client_info` remains valid during those callbacks and is deleted after `onClose` returns. External main loops must not block waiting for `onClose` inside a sync callback.

## Threading and Library Lifetime

- Initialize, dispatch, and destroy the runtime on the host UI thread. Windows `runtime_init` depends on the thread that created the message window continuing to pump messages; macOS depends on the main thread's CFRunLoop. Removing the event source cancels pending wakeups. Linux uses `runtime_init_external`.
- In external mode, `onWakeup` may be invoked from background threads and should only signal the owning thread to call `runtime_poll`. Do not destroy or unload the runtime inside `onWakeup`. On native platforms, `runtime_close_client` may be called from other threads.
- Business callbacks may request `runtime_destroy`, with actual cleanup potentially deferred until the outermost frame returns. After all calls, callbacks, and posted work exit, call the loader's `close` or C# `Dispose` on the initializing thread.
- C/C++ loaders verify completion via the dedicated export `runtime_try_destroy`. Calling `close` from another thread, during a sync wait, or inside an active callback keeps the library loaded (`is_loaded` remains true); retry after exiting the callback on the initializing thread. Deploy updated loaders together with matching libraries.
- Within each Node.js, Python, and C# binding, the first wrapper instance that initializes successfully owns session teardown. The same instance may call init repeatedly; another instance's init fails. Non-owning instances clean up only their own listeners and handles. Native C and C++ APIs operate directly on the process-wide runtime.
- In Python use `with runtime_host_open(path) as host`; in C# use `using`. Wrappers hold native callback references — explicitly call `close()` or `Dispose()` on the owning thread rather than relying on garbage collection.

## SDK Layout and Debug Host

Acquire per-connection adapters via `host.adapter(clientId)` in C++, Python, or Node.js, or `host.Adapter(clientId)` in C#. Discard the adapter after the peer disconnects. Existing ID-based APIs remain supported. When compiling C# from source, also include `common/dispatch/RuntimeEndpoint.cs`. Installed Python modules depend on `_rapidlink_runtime.py` in the same directory.

Preserve the relative layout between `include/` and `loader/` after installation. Include `runtime-sdk.h` or `runtime-sdk.hpp` when linking directly. For dynamic loading use `loader/c/runtime-sdk-c.h`, or in C++ include `loader/cpp/runtime-sdk-cpp.h` before `runtime-sdk.hpp`. Python and C# wrappers reside in `python/` and `csharp/` and accept the absolute path to the shared library.

`bin/runtime-debug-host` on Windows and macOS uses the native main loop and prints process ID, port, and protocol versions at startup. It echoes requests expecting replies; pass `--once` to destroy cleanly and exit after the first client disconnects. Example source lives in `examples/debug-host/main.cpp`.

## Standalone Build and Test

Requires CMake 3.21+. Windows presets use Visual Studio 2022. Run the commands below inside `host/`.

```powershell
cmake --preset release-dll-x64
cmake --build --preset release-dll-x64 --parallel
ctest --preset release-dll-x64
cmake --install build/msvc-release-x64 --config Release --prefix build/sdk-x64
.\build\sdk-x64\bin\runtime-debug-host.exe --once
```

Substitute `debug-dll-x64`, `release-dll-x86`, or `debug-dll-x86` as needed. Pass `-DRUNTIME_BUILD_STATIC=ON` to build a static library. MSVC defaults to `/MT` in Release and `/MTd` in Debug; match CRT settings when linking statically. List registered tests with `ctest --preset release-dll-x64 -N`. Python binding tests require an interpreter matching the DLL architecture; C# tests require `csc.exe` (overridable via `-DRAPIDLINK_CSC=...`).

Run the commands below from the repository root:

```sh
cmake -S host -B host/build -DCMAKE_BUILD_TYPE=Release -DRUNTIME_BUILD_NODE=ON
cmake --build host/build --parallel
ctest --test-dir host/build --output-on-failure
cmake --install host/build --prefix host/build/sdk
npm --prefix host/typescript install
npm --prefix host/typescript run test:pack
```

## WASM Host Verification

CI uses Emscripten 4.0.23 and Node.js. After activating emsdk, run the commands below from the repository root to link the final JS and WASM outputs and verify host initialization, metadata callbacks, and slot reclamation using both `SharedArrayBuffer` and plain `ArrayBuffer`:

```sh
emcmake cmake -S host -B build/wasm -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build/wasm --target runtime-wasm-test --parallel
ctest --test-dir build/wasm --output-on-failure --no-tests=error
```

When a Worker uses external dispatch mode, initialize via `runtime_init_external` and drive ready work with `runtime_poll`.
