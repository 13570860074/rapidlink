English | [简体中文](./README.zh-CN.md)

# RapidLink Client (`client/`)

`client/` provides the standalone native Client and the TypeScript SDK. Both share WebSocket handshake, shared-memory transport, and host discovery logic. The browser entry is pure TypeScript.

## ABI v1 Conventions

Loaders verify ABI v1, Envelope v1, and all required exports at startup. Async task, stream, and event interfaces take callback function pointers directly; passing `NULL` routes plain replies to `onReply`.

When a synchronous call fails, result pointers, counts, and reply fields are cleared. `data` and `capacity` remain caller-owned; free any previously returned overflow buffer before reusing `out`. Python and C# version queries continue returning the values captured at load time after close. To record callback exceptions, set `on_callback_error` in Python or `CallbackError` in C#; reporters execute on the callback thread, while wakeup callbacks may arrive from background threads.

## Native Integration

Run the commands below from the repository root to generate the standalone SDK (no Node.js or libuv required):

```bash
cmake -S client -B build/client-sdk -DCMAKE_BUILD_TYPE=Release
cmake --build build/client-sdk --config Release --parallel
cmake --install build/client-sdk --config Release --prefix ./dist/client-sdk
```

| Language | Entry Point in Install Prefix | Per-Connection Sync Call |
| --- | --- | --- |
| C | `include/client-sdk.h` or `loader/c/client-sdk-c.h` | `rl_client_sync_task(&options, &out)` |
| C++ | `include/client-sdk.hpp` (include `loader/cpp/client-sdk-cpp.h` first when dynamically loading) | `client.adapter(id).taskSync(options, out)` |
| Python | `python/rapidlink_client.py` and `python/_rapidlink_runtime.py` | `peer.task_sync(flag, data, buffer)` |
| C# | `csharp/RapidLinkClient.cs` and `csharp/RuntimeEndpoint.cs` | `peer.TaskSync(flag, data, buffer, out ctrl)` |

Each native Client library instance belongs to a single thread. Register a wakeup callback via `rl_client_init_external`; it may fire from a background thread and should only signal the owning thread to run `rl_client_poll()`. You may also pass `NULL` and poll from your own loop. Handshakes, I/O, callbacks, and teardown all run on the owning thread. During synchronous calls, the peer must have an independent thread or process driving its main loop.

1. Enumerate local hosts with `rl_client_list_hosts`, or supply a known port. Start connecting with `rl_client_connect`. Returning true means the request was accepted; the callback fires once when the handshake finishes (with ID `0` on failure or destruction).
2. Register listeners with `rl_client_on` and select adapters by connection ID. Echo each message's `id` and `seq` on reply. Reply or cancel immediately during sync re-entry. Deferred async callbacks execute after waits finish.
3. Zero-initialize `out` for `rl_client_sync_task`, then fill `data` and `capacity` if reusing a buffer. Pass `NULL` as `out` to wait for completion without reading a reply. Free standalone replies from sync streams/events and host info snapshots with `rl_client_free`. Callback arguments are valid only during the callback.
4. Close one connection with `rl_client_close`, or end the entire session with `rl_client_destroy`. C++ adapters store only the local connection ID; re-acquire them after disconnects or restarts. Dynamic loaders must unload only after the outermost calls and callbacks return.

### Synchronous Task Reply Buffers

Each call sends a single request. When the buffer is large enough, non-empty payloads are written directly into it. When omitted or too small, the runtime returns a standalone reply and leaves the original buffer unchanged. Prepare a separate buffer for each nested re-entry layer.

```c
uint8_t storage[1024];
runtime_reply_buffer_t out = {0};
out.data = storage;              /* Omit these two lines to receive a standalone reply */
out.capacity = sizeof(storage);
if (rl_client_sync_task(&options, &out)) {
    /* Read out.reply.ctrl, out.reply.payload, and out.reply.payloadLen */
    if (out.overflow) rl_client_free(out.overflow);
}
```

- In C and C++, after reading `out.reply`, free only a non-NULL `out.overflow`; the caller retains ownership of `data`. Non-NULL pointers returned directly by C++ `peer.taskSync(options)` are released via `peer.free`.
- In Python, `peer.task_sync(flag, data)` returns `Envelope.payload` as `bytes`, or as a `memoryview` over the active slice when `buffer` is provided. Copy it if retained.
- In C#, `peer.TaskSync(flag, data)` returns `RuntimeEnvelope`. The array overload `peer.TaskSync(flag, data, buffer, out ctrl)` returns `ArraySegment<byte>?`; use only its active slice and retain `Array` for reuse.

The Python example below assumes `library_path` points to the Client shared library and `port` points to a running echo host:

```python
from threading import Event
from rapidlink_client import RuntimeClient, EnvelopeCtrl

ready = Event()
with RuntimeClient(library_path) as client:
    opened = []
    if not client.init_external(ready.set) or not client.connect(port, opened.append):
        raise RuntimeError("Client startup failed")
    while not opened:
        ready.wait()
        ready.clear()
        while client.poll():
            pass
    peer = opened[0]
    if peer is None:
        raise ConnectionError("Handshake failed")
    result = peer.task_sync(1, b"hello", bytearray(64))
    if result is not None:
        if result.ctrl & EnvelopeCtrl.ERROR:
            raise RuntimeError(bytes(result.payload))
        print(bytes(result.payload))
```

See full two-sided examples in [C++](tests/native-test.cpp), [Python](tests/test_client.py), and [C#](tests/ClientBinding.cs). When compiling C# from source, the shared file is `common/dispatch/RuntimeEndpoint.cs`.

## TypeScript Integration

Node.js connects libuv via `src/node-binding/`, sharing the connection layer and C++ synchronous wait stack with the standalone native SDK. TypeScript preserves cross-channel async scheduling and raw-frame APIs so a single application can mix native, browser, and WASM channels.

Plugins discover hosts via `RuntimeClient` and register their own [RuntimeAdapter](typescript/README.md#using-runtimeadapter-per-connection) instances, each handling [business calls](typescript/README.md#business-calls) for one connection. The TypeScript codec is installed from npm while the native addon uses the repository's C++ codec; both use the 48-byte [Envelope v1](../envelope/README.md) header. `ChannelClient`, the native binding loader, control protocol, and internal managers live in `@rapidlink/client/advanced`. See [SDK Entry Points](typescript/README.md#sdk-entry-points).

## Host Discovery and Transport

1. **Zero-Side-Effect Multi-Environment Discovery (`runHostApps` / `runHostAppsAsync`)**:
   - **Node.js / Native processes** scan local host registry files via the [shared registry reader](../common/host-registry/host-registry-reader.h), verify file locks, and clean up stale files from crashed processes without probing network ports.
   - **Browser web frontends** first request `GET /.rapidlink/v1/hosts` on port `12500`. If that fails, is invalid, or returns empty, they probe `12501..12529` in parallel and pick the first valid non-empty list. Discovery uses HTTP only.
     Returned host lists may include ports `12530` and above. If none of the entry ports respond, browsers cannot auto-discover higher-port hosts; connect directly with `client.registerAdapterAsync(port, adapter)` when the port is known.
   - **In-page WASM virtual hosts** register via `registerLocalHost`. Omitting `hostPort` auto-allocates starting at `100001`. Explicit `hostPort` and Hub `virtualPort` values must be integers in `65536..2147483647`; `0` or invalid values throw `RangeError`.
2. **Transparent Fast Track Shared Memory & Browser Sync Fallback**:
   - After completing the JSON control handshake over WebSocket, native clients negotiate an upgrade via `CreateFastChannelTask` (`0xFFFF0005`) to a dedicated per-connection shared-memory channel (`1 MiB` single slot, `64 MiB` max reassembled frame), supporting `sendAsync` and zero-copy borrowed reply views via `sendRequestSync`. If upgrade times out, it falls back to WebSocket; pure browsers use WebSocket for async messages paired with same-port `POST /.rapidlink/v1/wheel` long-polling for `sendSync` and nested re-entrant calls.
   - Once upgraded, shared-memory I/O faults close that connection and settle pending waits as disconnected. After reconnecting, business logic decides whether to resubmit commands.
   - While a WebSocket main-thread batch is still being delivered, new messages continue queuing. Multiple frames coalesced into the same slot preserve arrival order even across sync re-entry.
   - The `CreateFastChannel` request payload is `{}`. When reply slot state equals `2`, the client atomically zeroes it after reading and wakes the host via the existing request semaphore or event. Ordinary replies require no extra notification.

## Event Subscriptions

Per connection, identical `flag` and filter-byte pairs share one host subscription. The first registration sends `Open` and the last unsubscribe sends `End`. Filter bytes are compared only at registration time; subsequent events route by remote ID. Different connections, flags, or filter bytes remain independent.

| Client Adapter | Register and Return Local Handle | Remove Once | Remove All Registrations of Same Callback on Connection |
|---|---|---|---|
| TypeScript | `const h = peer.subscribe(42, filter, fn)` | `peer.unsubscribe(h)` | `peer.unsubscribe(fn)` |
| Python | `h = peer.subscribe(42, data, fn)` | `peer.unsubscribe(h)` | `peer.unsubscribe(fn)` |
| C# | `ulong h = peer.Subscribe(42, data, fn)` | `peer.Unsubscribe(h)` | `peer.Unsubscribe(fn)` |
| C++ | `uint64_t h = peer.subscribe(options, fn, user)` | `peer.unsubscribe(h)` | `peer.unsubscribe(fn)` |

TypeScript, Python, and C# allow omitting the filter parameter; callbacks receive one business message. Handlers run in registration order; when a reply is requested, the last returned byte array is sent (or empty bytes if none). C# accepts `Action<RuntimeEnvelope>` or `Func<RuntimeEnvelope, byte[]>`. C++ uses `runtime_event_callback_t`, allowing `reply` inside the handler (sending empty bytes automatically if omitted). Unsubscribing inside a callback does not interrupt the current snapshot; C++ `user` pointers must remain valid until the dispatch round completes.

Callback handles are valid only for unsubscribing. To trigger events actively, read the remote ID from `message.id` or use raw callback-less subscriptions. Raw calls and C `rl_client_subscribe` return the shared remote ID, and each registration must be paired with an unsubscribe. Remote `End` or disconnect cleans up automatically. Registration failure returns `0`; failed unsubscribe returns `false`.

## Calls and Callbacks

The Host orders cross-plugin calls. During a sync wait, the Client continues processing reverse calls, one-way notifications, reply matching, and cancels. Independent async requests and completion callbacks are queued by the task layer and run after the current JS call stack exits. One-way `send` transmits immediately. On the same stream or subscription, subsequent one-way and sync frames flush queued preceding frames first.

`taskAsync`'s `onTaskId` retrieves the ID needed for cancellation. After opening a stream, data and end frames require `taskId`. On event trigger or unsubscribe, the host looks up the subscription by connection and `eventId`; omitting `flag` or passing `0` reuses the subscription value. Generic wait APIs accept only requests, streams, and events — use `reply`, `replyError`, and `cancel` for replies and cancellations.

Synchronous waits have no business timeout. When a reverse call carrying `ExpectReply` arrives during a wait, the handler must reply within that callback. If no listener exists, the handler throws, or it fails to reply during sync re-entry, the Client sends an error reply.

A single JS thread allows at most 64 concurrent unresolved synchronous calls. Beyond that limit, `sendSync` and `sendRequestSync` return `null` before sending. Existing calls keep completing normally, and sync calls resume after unwinding.

[Nested Calls and CPU](../BENCHMARK.md#nested-calls-and-cpu) covers the full path where a plugin calls `sendRequestSync`, the host calls back synchronously, the plugin queries the host again synchronously, and every frame unwinds. The Client CPU column includes all threads of the Node.js process.

When multiple waits exist on the same stream, `Cancel(id, seq)` with a non-zero `seq` cancels only that frame; `seq = 0` cancels all sync and async waits for that ID on the connection. After updating the sync stack, the transport still passes full-stream cancels to the task layer. Cancels matching an outbound wait do not also fire `RuntimeAdapter.onCancel`.

Normal disconnects and `adapter.close()` stop I/O on that connection. Close notifications during sync waits are deferred; matched replies keep their results, unfinished dedicated callbacks receive `null`, and `onClose` fires last. Explicit `destroy()` synchronously clears all connections and queued work, settling undelivered dedicated callbacks and `sendAsync` requests once with `null`.

## Connecting One RuntimeClient to Multiple Hosts

Multiple hosts of the same version may share the same `hostType`. Distinguish instances by `processId` and `hostPort` during discovery, and store per-document/session state on each connection's adapter. `client.adapters()` lists live instances and `client.findAdapter(clientId)` looks up the original object by ID. After a host restarts, register a new instance even if the port is reused. Copy `sendRequestSync()` results immediately with `?.slice()` if retained across calls, because querying another host can also overwrite the borrowed view.

You may invoke `registerAdapterAsync` in parallel with a distinct adapter per host. The native layer confirms per connection that the protocol version is registered and prior channel-state notifications have fired before handing control to JS. Init requests may be sent inside `onBeforeExpose` or immediately after registration succeeds. Connections that fall back to WebSocket also complete initialization with `isFastChannel()` returning `false`.

While the Client is synchronously waiting on A, an independent `taskSync` arriving from B receives a `Busy` error reply before reaching JS listeners. Same-chain sync re-entry is allowed and must reply immediately; the SDK manages causality IDs automatically. Independent `taskAsync` calls run after the current JS call stack exits.

After building both ends, run `node client/typescript/test/multi-host.stress.mjs 120 1000` from the repository root. The script spawns four independent native Host processes simulating two `acad2024`, one `acad2026`, and one `revit` instance. The `crossPlugin` case attaches a second plugin process to verify same-chain cross-connection callbacks, rejection of independent calls after `await`, and recovery on subsequent calls. The first argument is overlap rounds per group (every 12 rounds cover all ordered host pairs); the second is extra four-host connection rounds (omit to skip).

On macOS ARM64, the count of initial `sendAsync` calls returning `null` across 4,000 parallel connects dropped from [8 before the fix](../docs/benchmarks/2026-12-30-multi-host.json) to [0 after the fix](../docs/benchmarks/2026-12-30-multi-host-bind-fix.json). The script asserts `firstCalls`, so even a failed first request that succeeds on retry fails the test. It reports `waitingAtEntry` (listener entries during sync wait) and `busy` (rejections before business execution) separately.

## Native Module

Client and Host share ABI v1 and communicate over Envelope v1. The loader verifies `abiVersion()`, `envelopeVersion()`, and required methods. If the platform prebuild is absent, `RuntimeClient` falls back to HTTP discovery and WebSocket. If present but unloadable or mismatched, `init()` throws.

A single native module can bind to only one Node.js environment's libuv event loop. Multiple `RuntimeClient` instances in that environment share the module. Loading it concurrently in another Worker fails with `ERR_RAPIDLINK_NATIVE_IN_USE`. Destroying one Runtime does not transfer ownership; another Worker can take over only after the owning environment exits. Workers using only the browser entry and WASM SAB are unaffected.

## Build and Test

Run from the repository root. End-to-end tests require Host and Client native addons built from the same source version:

```sh
cmake -S . -B build/client-tests -DCMAKE_BUILD_TYPE=Release -DRAPIDLINK_BUILD_CLIENT_NODE=ON -DRAPIDLINK_BUILD_HOST_NODE=ON
cmake --build build/client-tests --config Release --target node_native runtime_node --parallel
npm --prefix host/typescript install
npm --prefix host/typescript run build
(cd client/typescript && npm ci)
npm --prefix client/typescript run test:integration
npm --prefix client/typescript run test:pack
```

Windows uses VS 2022 and matching Node headers and import libs for the target architecture. Set `NODE_HEADER_ROOT` to the `node-gyp` cache directory containing `include/node/node_api.h` and `x64/node.lib` or `ia32/node.lib`. MSVC defaults to `/MT` or `/MTd` (matching Envelope) and loads Node exports via `delayimp` from the host executable so renamed Electron binaries are supported.

On Windows, choose `npm --prefix client/typescript run native:win:x64`, `native:win:x86`, or `native:win:arm64` for the target architecture. Test processes must match the addon architecture. Before releasing, also verify native loading, connection, sync callbacks, and shutdown inside your target Electron application.
