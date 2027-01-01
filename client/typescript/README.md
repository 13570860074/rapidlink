English | [简体中文](./README.zh-CN.md)

# @rapidlink/client

`@rapidlink/client` discovers hosts, sends tasks, and listens to events. Its sole runtime dependency is `@rapidlink/envelope` from npm.

The client supports Envelope v1 only. Both the native addon and the TypeScript codec use the fixed 48-byte header.

The npm package bundles a Windows ARM64 native addon. On Windows ARM devices, ARM64 Node.js or Electron processes load the ARM64 addon, while x64 processes load the x64 addon.

## Dual Entry Conditional Exports

- **Node.js / Electron entry (`"import"` -> `./dist/index.js`)**: Automatically loads `prebuilds/node_client_<platform>_<arch>_v1.0.0.node` for the current platform/architecture (discovering live local hosts with zero network probing via OS file-locked registry files, auto-upgrading to per-connection dedicated Fast Track shared-memory channels, and supporting native `sendSync` / `sendRequestSync` RPC). It falls back to HTTP discovery and WebSocket only when the platform prebuild is absent.
- **Browser entry (`"browser"` -> `./dist/browser.js`)**: Zero `node:*` imports. Browsers query `GET /.rapidlink/v1/hosts` on live hosts in `12500..12529`, whose responses may include higher ports. If none of those entry ports respond, you can still connect directly with `client.registerAdapterAsync(port, adapter)` when the port is known. Supports zero-copy sync/async communication with in-page Worker WASM hosts (virtual ports `100001+`, live `hostType` and `metadata` sync) via `WasmSabHub` / `WasmSabChannel` (`SharedArrayBuffer` + `Atomics.wait`).

### Native Addon Compatibility

- Validates Client ABI 1 and the `@rapidlink/envelope` protocol version on load. If the binary is corrupt, mismatched, or fails to initialize, `await client.init()` throws. Calling `loadNativeConnectionBinding()` explicitly also throws when the file is missing.
- Multiple `RuntimeClient` instances can coexist within the same Node.js environment. Loading the same native addon concurrently from another Worker throws `ERR_RAPIDLINK_NATIVE_IN_USE`; ownership is released only when the owning environment exits. For multi-threaded compute, dedicate one thread to CAD connections and submit jobs from Workers via message passing.

## SDK Entry Points

Plugins import `RuntimeClient` and `RuntimeAdapter` from the main entry. One client can manage multiple host connections, and each adapter binds to a single connection. Host-specific business packages instantiate adapters; RapidLink handles handshakes, routing, and teardown.

| Entry Point | Main Exports |
| --- | --- |
| `@rapidlink/client` | `RuntimeClient`, default instance `runtimeClient`, `RuntimeAdapter`, host and connection options, business message types and enums |
| `@rapidlink/client/advanced` | `ChannelClient`, `RuntimeClientApplication`, native binding loader, managers, control protocol, port constants, WASM channel, and local host registration APIs |

`RuntimeClient` exposes 11 methods:

| Purpose | Methods |
| --- | --- |
| Lifecycle | `init()`, `destroy()` |
| Host discovery | `runHostApps(callback, options?)`, `runHostAppsAsync(options?)` |
| Register adapter instance | `registerAdapter(host, adapter, callback, options?)`, `registerAdapterAsync(host, adapter, options?)` |
| Query connections | `adapters()`, `findAdapter(clientId)` |
| Global listeners | `onOpen(adapter => ...)`, `onClose(adapter => ...)`, `off(listenerId)` |

Both Node and browser pairs share implementation modules. When deploying browser artifacts manually, keep the generated sibling chunks alongside the entry files.

## Using RuntimeAdapter per Connection

Business packages can subclass `RuntimeAdapter` with custom constructor arguments and domain methods. Pass the constructed instance to `RuntimeClient` — no class or constructor registration is required.

```ts
import { RuntimeAdapter, RuntimeClient } from "@rapidlink/client";

class ArxAdapter extends RuntimeAdapter {
    constructor(readonly queryFlag: number) { super(); }

    queryColor() {
        return this.taskAsync({ flag: this.queryFlag });
    }
}

const client = new RuntimeClient();
await client.init();
try {
    client.onOpen(adapter => console.log("Connected", adapter.hostInfo()?.processId));
    const hosts = await client.runHostAppsAsync();
    const instances = hosts.filter(app => app.hostType === "acad2024");
    await Promise.all(instances.map(async app => {
        const cad = new ArxAdapter(1001);
        if (!await client.registerAdapterAsync(app, cad)) return;
        console.log(app.processId, await cad.queryColor());
    }));
} finally {
    client.destroy();
}
```

- `registerAdapterAsync(host, adapter, options?)` returns `Promise<boolean>`. The callback form is `registerAdapter(host, adapter, ok => { ... }, options?)`. Both accept a discovery result or port number, with identical `metadata` and `onBeforeExpose` options. Inside the hook, the adapter can already send initialization requests; registration completes only after opening succeeds.
- Each connection uses one adapter instance. Failed handshakes or rejected hooks allow retries, whereas an adapter that is registering or already opened cannot be bound again. `adapter.close()` closes only that connection, resetting `clientId()` to `0` and `hostInfo()` to `null`.
- Adapter task, stream, subscription, event, reply, and cancel methods omit `clientId`. Async completion callbacks receive only the reply or `null`. Sync re-entry callbacks keep the active call chain and should call `reply` or `replyError` immediately during a sync wait.
- `client.adapters()` returns a snapshot of exposed live instances; `client.findAdapter(id)` returns the registered instance or `null`. Handshaking connections, closed connections, and channels opened directly via the advanced entry are excluded.
- `client.onOpen` and `client.onClose` both receive the original adapter instance. It is visible in queries during `onOpen` and removed before `onClose`. An adapter's own `onOpen` and `onClose` take no arguments. You can safely key session maps directly by the adapter instance.
- `adapter.off(listenerId)` removes only generic listeners (`onTask`, `onEvent`, etc.). Remove `subscribe` handlers with `unsubscribe`.

## Business Calls

Once connected, invoke task methods on the adapter with a business `flag` and optional binary payload. The example below queries color via `taskAsync` while serving synchronous queries from the host:

```ts
import { RuntimeAdapter, RuntimeEnvelopeCtrl } from "@rapidlink/client";

async function queryColor(cad: RuntimeAdapter, readColor: () => Uint8Array) {
    const listener = cad.onTask(message => {
        if (message.flag !== 1001) {
            if (message.ctrl & RuntimeEnvelopeCtrl.ExpectReply) cad.replyError({ taskId: message.id, seq: message.seq });
            return;
        }
        if (message.ctrl & RuntimeEnvelopeCtrl.ExpectReply) {
            cad.reply({ taskId: message.id, seq: message.seq, payload: readColor() });
        }
    });
    try {
        const result = await cad.taskAsync({ flag: 1001 });
        if (!result) throw new Error("Request did not complete");
        if (result.ctrl & RuntimeEnvelopeCtrl.Error) throw new Error("Host returned an error");
        return result.payload;
    } finally {
        cad.off(listener);
    }
}
```

| Category | One-Way | Sync | Async |
| --- | --- | --- | --- |
| Task | `task` | `taskSync` | `taskAsync` |
| Stream | `stream` | `streamSync` | `streamAsync` |
| Event frame | `event` | `eventSync` | `eventAsync` |

- `task` and `stream` return a non-zero ID on success and `0` on failure. Open a stream with `type: RuntimeStreamType.Open`, send subsequent frames with the returned `taskId`, and close with `RuntimeStreamType.End`.
- Event triggers and unsubscribes require `eventId`. Omitting `flag` or passing `0` reuses the subscription's stored value; a non-zero value applies only to the current frame.
- Async methods return a Promise by default. Passing a `(reply) => void` callback returns a boolean indicating whether submission succeeded. Use `onTaskId` on `taskAsync` to obtain the in-flight ID for `cancel({ taskId })`; pass a non-zero `seq` to cancel a single frame.
- `reply` and `replyError` match by connection, task ID, and sequence number; each request accepts only one successful reply. Reverse callbacks received during a sync wait should be replied to or canceled before the handler returns.
- `IRuntimeEnvelope` contains only `type`, `ctrl`, `id`, `seq`, `flag`, and `payload`. Control bits use `RuntimeEnvelopeCtrl`. Omitting `payload` defaults to an empty byte array.
- The second argument to `adapter.taskSync({ flag, payload }, buffer)` is optional. When large enough, `reply.payload` references the active slice of `buffer` — process it before reusing the buffer. When omitted or too small, a standalone reply is returned and the request runs only once. Use separate buffers for nested callbacks, and check `reply.ctrl` for business errors.
- Subclasses can call `protected sendRequestSync(flag, payload)` to read a borrowed byte view of the sync reply directly. The next sync call may overwrite this memory, so copy immediately if retained across calls.

## Event Subscriptions

On a single connection, identical `(flag, filterBytes)` pairs send only one `Open` to the Host. Omitted parameters, `null`, and zero-length arrays are equivalent. The SDK copies filter bytes, so the caller's buffer can be reused immediately after registration.

```ts
import type { IRuntimeEnvelope } from "@rapidlink/client";

const filter = Uint8Array.of(1, 2);
const refresh = (msg: IRuntimeEnvelope) => console.log(msg.payload);
const first = adapter.subscribe(42, filter, refresh);
const second = adapter.subscribe(42, Uint8Array.of(1, 2), msg => console.log(msg.id));

adapter.unsubscribe(first);  // Removes only refresh; second keeps receiving
adapter.unsubscribe(second); // Releases last registration and sends End to Host
```

- `subscribe(flag, handler)`, `subscribe(flag, payload, handler)`, and `subscribe({ flag, payload }, handler)` all return independent local handles (`0` on failure). The same function may be registered multiple times. `unsubscribe(handle)` removes one registration; `unsubscribe(handler)` removes all registrations of that function on the connection. Remote `End` or disconnect cleans up automatically.
- Callbacks execute in registration order; additions or removals during a dispatch take effect on the next dispatch. Exceptions in one callback do not abort others. When the Host expects a reply, the SDK replies once with the last returned `Uint8Array` (or empty bytes if none). Normal dispatch awaits Promises sequentially; sync re-entry uses only synchronous return values. Manual replies or cancellations prevent duplicate replies.
- To trigger events actively, `subscribe({ flag, payload })` returns the raw `eventId`. Repeated calls share that ID and each must pair with `unsubscribe({ eventId })`. When only one raw registration exists with no callbacks, `subscribe({ eventId, flag, payload })` updates its filter; shared or conflicting updates return `0`.
- Callback handles are valid only for unsubscribing. Use the raw `eventId` or received `message.id` to trigger. Events matching subscription callbacks go to those handlers first; unmatched events fall back to `onEvent`. If the final `End` send fails, the registration is retained so you can retry.

## Advanced Entry and Migration

Business methods formerly on `RuntimeClient` have moved to `RuntimeAdapter` (e.g., `client.taskSync({ clientId, flag })` is now `adapter.taskSync({ flag })`). Import `ChannelClient` from `@rapidlink/client/advanced` when you need ID-based operations, raw frame control, or low-level service access. It can be used standalone or share an application container with the main entry:

```ts
import { RuntimeClient } from "@rapidlink/client";
import { ChannelClient, RuntimeClientApplication } from "@rapidlink/client/advanced";

const application = new RuntimeClientApplication();
const client = new RuntimeClient(application);
const channels = new ChannelClient(application);
await client.init();
try {
    channels.onOpen(id => console.log("Channel opened", id));
    // Both entry points share connections, tasks, and listeners in this container.
    const { clientId } = await channels.connectChannelAsync(12500);
    if (clientId) channels.closeChannel(clientId);
} finally {
    client.destroy();
}
```

- Default-constructed instances maintain separate connection tables. When sharing an explicit container, initialize and destroy only once; calling `destroy()` on either entry closes all connections in that container.
- `ChannelClient` connection events receive IDs. Business messages dispatch to the connection's adapter first; categories without an adapter listener fall back to the shared container's `ChannelClient` global handlers.
- Read the Envelope version via `app.envelopeProtoVersion` and the control protocol version via `CONTROL_WIRE_VERSION` from the advanced entry.
- Custom `ConnectService` implementations must provide `hasClient(clientId)` accepting only connections owned by that instance. When driving the internal task layer directly, call `prepareClient(clientId, envelopeVersion)` once after connection readiness before dispatching messages or open events.
- Generic `send` allocates an ID automatically only when initiating a request, opening a stream, or subscribing to an event. Subsequent frames, replies, and cancels must supply `id`.
- `sendSync`, `sendAsync`, `sendAuto`, and `send` with a reply callback accept `IRuntimeWaitOptions` for requests, streams, and events. Use `reply`, `replyError`, `cancel`, or callback-less `send` for responses and cancels.
- Passing a `Response` directly to `sendSync`, `sendAsync`, or `sendAuto` in JavaScript still sends a one-way matching reply and returns `null`. Passing a `Cancel` returns `null` without canceling anything. Attaching a callback to a response or cancel frame in `send` returns `0` without sending.

## Connection Capabilities and Auto Dispatch

- Each adapter operates only on its bound connection. Multiple instances can share the native module, and sync wait state is shared across the same JS thread.
- Native connections connect in parallel. Before `onBeforeExpose` runs, the connection's protocol version and channel state are already registered, so initialization requests can be sent immediately without waiting for other connections.
- If shared-memory upgrade fails, the connection continues over WebSocket. A fault on an active fast channel closes that connection without re-sending across transports. When WASM cannot enable `SharedArrayBuffer`, supply `createChannel` to bridge Worker messages.
- `onBeforeExpose` is a synchronous initialization hook that may send init requests. If it returns `false`, throws, closes the connection, or destroys the instance, adapter registration returns `false`, direct channels return `{ clientId: 0, app: null }`, and unexposed connections do not trigger business `onOpen` or `onClose`.
- On disconnect or `adapter.close()`, matched replies are delivered first, pending requests settle with `null`, and `onClose` fires last. Disconnects occurring during a sync wait are notified after the call stack unwinds; keep listeners attached until `onClose` fires.
- `destroy()` settles undelivered dedicated callbacks and async requests (including matched queued replies) with `null` before returning. Exposed connections fire `onClose` at most once. Promise `then` and `await` continuations may still run after `onClose` or `destroy()` returns.
- Replies match per connection by `(id, seq)`. Setting `ExpectReply` manually without a callback routes replies to `onReply`. Duplicate in-flight keys cause `send` to return `0` and sync/async wait methods to return `null`. After canceling, prefer a new ID to avoid late replies colliding with reused keys.
- In Node.js, `adapter.unref()` releases only that connection's keep-alive handle; requests still awaiting replies keep the process alive until reply, cancel, or disconnect. Browsers need no keep-alive timers.
- `adapter.isFastChannel()` reports whether the connection uses Native shared memory or WASM SAB.
- `adapter.supportsSync()` reports whether the connection and thread support explicit synchronous calls.
- `sendAuto()` prefers sync calls on Native fast channels. Browser WebSocket defaults to async. WASM defaults to async; enabling `allowSyncAuto` also requires `Atomics.wait` support on the thread and `sendSync` on the channel.
- Synchronous waits continue until reply, cancel, or disconnect. The 10-second browser long-poll renewal never interrupts a business request.
- Client instances on the same JS thread share a 64-level sync nesting limit. A 65th `sendSync` or `sendRequestSync` returns `null` before sending. Existing calls continue unwinding cleanly, and the connection stays usable afterward.
- When a host cancels a stream with `seq=0`, all sync and async waits on that connection for that ID return `null`. A non-zero `seq` cancels only that frame. Cancels matching an outbound wait do not also trigger `onCancel`.
- `sendSync` and `sendRequestSync` mark synchronous waits automatically; `sendAuto` follows the path selected. `sendAsync` and callback `send` issue async requests. Plain one-way `send` transmits immediately. Callers never set or forward `Sync`; control bits in business callbacks remain unchanged.
- When both peers support it, independent async requests arriving during a wait are deferred until the JS stack unwinds. Same-chain sync re-entry is allowed and may flush preceding frames on the same stream or subscription. When `isWaitingSync()` is true, callbacks with `ExpectReply` should reply immediately. SDKs propagate causality IDs automatically; sync requests from other chains receive a `Busy` error reply before reaching listeners.
- Inside a sync wait, business handler, or async completion callback, `sendAsync` and requests with callbacks or `ExpectReply` are registered first and sent after the JS stack unwinds. Async replies matched during a sync wait are also delivered after unwinding. One-way messages send immediately; sync and one-way frames on the same stream or subscription flush queued preceding frames first.
- In browsers, deferred requests send over WebSocket after sync polling exits. If any frame expecting a reply rode along with sync polling, the outermost exit sends an extra Wheel Reset to retrieve queued messages.
- On sync XHR transport errors, unexpected HTTP statuses, truncated response frames, or Wheel Reset failure, the client closes the connection to release the host wait and returns `null` for unfinished requests. Executed tasks are never rolled back or retried automatically. Valid empty responses continue polling.
- When calling the native binding or `WasmSabChannel.sendSync` directly, frames must include `ExpectReply`. High-level `ChannelClient.sendSync` sets it automatically for requests, streams, and events.

The single-frame limit is 64 MiB including the 48-byte Envelope v1 header (up to 67,108,816 payload bytes). Browser sync XHR merges complete frames in queue order up to 64 MiB per batch; larger totals upload in multiple batches with only the final batch entering long-polling. Use `Stream` to send models larger than a single frame.

SAB header index 8 coordinates connection IDs across Workers. Slot index 6 is `SLOT_REP_NOTIFY_SEQ` and index 7 is `SLOT_REP_WAITING`.

## Build and Test

Run `npm ci` inside `client/typescript`. The lockfile installs `@rapidlink/envelope@1.2.0` from npm. For joint candidate verification, set `RAPIDLINK_TEST_PACKAGES` to a matching batch of three npm tarballs. Cross-process tests also require both native addons and the Host TypeScript package.

In the source repository, run `npm run native:win:arm64` to build the Windows ARM64 addon (requires Visual Studio C++ ARM64 build tools and `arm64/node.lib`). On macOS or Windows, Zig cross-compilation provides `native:linux:x64`, `native:linux:arm64`, and `native:linux:x86` for glibc Linux (Windows also requires Ninja).

| Command | Description |
| --- | --- |
| `npm test` | Builds the SDK, checks `NodeNext` and `Bundler` declarations, and runs tests (skipping optional cases when build outputs are absent). |
| `npm run test:integration` | Preloads both native addons and fails immediately if dependencies are missing. |
| `npm run test:pack` | Installs the real npm tarball in a temp dir and verifies licenses, browser bundling, type declarations, cross-process calls, version errors, and missing-addon fallback. |
| `node test/sync-async.stress.mjs host-async 1000` | Verifies async updates do not interleave inside consecutive sync queries. Use `host-sync` or `plugin-ui` for other entry paths. |
| `node test/sync-async.stress.mjs wakeup 10000` | Verifies Host wakeups after sync waits via the Client's next deferred request without extra probe messages. |
| `node test/sync-async.stress.mjs reply-wakeup 10000` | Verifies Client wakeups after sync waits via the Host's next deferred request on the reverse channel. |

`npm pack` rebuilds TypeScript outputs. Place distributed native binaries into `prebuilds/` beforehand. Set `RAPIDLINK_PACKAGE_TARGETS` before `npm publish`; the list must match packaged platforms exactly (initial release covers macOS and Linux x64 & ARM64, plus Windows x64, x86, and ARM64). Install tests load the native binary matching the current Node.js process architecture.
