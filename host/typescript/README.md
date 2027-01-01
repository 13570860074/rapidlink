English | [简体中文](./README.zh-CN.md)

# @rapidlink/host

`@rapidlink/host` (`v1.0.1`) wraps the RapidLink C++ `host/` runtime as a Node-API native addon (`runtime_node`) with strictly typed TypeScript APIs, and exports a zero-Node-dependency WebAssembly Host Worker `SharedArrayBuffer` bootstrapper via `@rapidlink/host/wasm`.

The host supports Envelope v1 only. The runtime reads and writes the fixed 48-byte header, and business callbacks receive messages via `IRuntimeEnvelope`.

The npm package bundles a Windows ARM64 native addon. On Windows ARM devices, ARM64 Node.js or Electron processes load the ARM64 addon, while x64 processes load the x64 addon.

## Business Messages

`IRuntimeEnvelope` exposes only `type`, `ctrl`, `id`, `seq`, `flag`, and `payload`. Event subscription snapshots also include `clientId`. Query the protocol version via `runtimeHost.envelopeVersion()` or `runtimeHost.clientInfo(clientId)?.envelopeProtoVersion`. Check `RuntimeEnvelopeCtrl.ExpectReply` to determine whether a reply is required, and `runtimeHost.isInSyncWait()` to check whether the current callback must complete before returning. The runtime manages the sync flag and causality chain automatically.

Only stream open frames (`type: RuntimeStreamType.Open`) may omit `taskId`. Subsequent data and end frames must reuse the existing stream ID. `onTaskId` applies only to `taskAsync` and lets you call `cancel` once the ID is assigned.

`onEvent` inspects `ctrl` bitwise: `RuntimeEnvelopeCtrl.Open` registers or updates a subscription, `RuntimeEnvelopeCtrl.End` unsubscribes or signals disconnect, and all other frames are event triggers. When `ExpectReply` is set, reply using the received `id` and `seq`. When a client triggers or unsubscribes, omitting `flag` or passing `0` reuses the subscription's stored value on that connection; non-zero values apply only to the current frame.

## Capabilities

- **Node.js / Electron Native Host (`@rapidlink/host`)**:
  - Reads the live host registry at startup, skips registered ports starting from `12500`, and tries up to 30 candidate ports. The first bound port serves both WebSocket and HTTP (including `POST /.rapidlink/v1/wheel` for browser synchronous long-polling).
  - Uses `FHostManager` to write `<pid>-<port>.json` records protected by OS file-handle liveness locks inside a platform-isolated directory (Windows `%TEMP%\rapidlink\hosts\`, Linux `$XDG_RUNTIME_DIR/rapidlink/hosts/`, macOS/POSIX `<TMPDIR|/tmp>/rapidlink-<uid>/hosts/`, overridable via `RAPIDLINK_RUNTIME_DIR`), and serves `GET /.rapidlink/v1/hosts` and `/.rapidlink/v1/info` on the same port (with `Access-Control-Allow-Private-Network: true`).
  - Supports initialization with `hostType` and `metadata` (up to `256 KB` text or binary metadata), self-inspection via `hostInfo`, and cross-host discovery via `listHosts`.
  - Automatically negotiates upgrades to a dedicated per-connection Fast Track shared-memory channel with native clients.
- **WASM Worker Host Bootstrapper (`@rapidlink/host/wasm`)**:
  - Pure JS/TS with zero Node native dependencies; exports `WASM_HOST_SAB_PROTOCOL` and `buildWasmHostWorkerScript(options)` to bridge an Emscripten WASM module with the `SharedArrayBuffer` multi-slot protocol inside a Worker, syncing updated `hostType` and `metadata` back to the main-thread virtual host registry via `host-meta` messages.

## Host Instances and Destruction

Multiple `RuntimeHost` instances within the same Node.js environment share the native service. The first instance whose `init()` succeeds owns the service; other instances can still register listeners, while their `init()` returns `false`. Calling `destroy()` on the owner ends the session and clears all listeners for that session; calling `destroy()` on other instances removes only their own listeners. Once stopped, a new owner can initialize the service.

When customizing `initExport`, `pollExport`, `shutdownExport`, or `moduleFactoryName`, pass a single identifier (ASCII letters, digits, underscores, or `$`, not starting with a digit). The script generator validates names and throws `TypeError` on invalid input.

When using `isSab: false` with a WASM Worker, the application must also supply `createChannel` to the client's `registerLocalHost` to bridge Worker `postMessage` traffic.

## Call Ordering

`taskAsync`, `streamAsync`, and `eventAsync` may run concurrently during normal dispatch and complete out of order. Independent requests submitted during a sync wait, business handler, or completion callback are deferred until normal dispatch resumes. `Promise.all` still returns results in input order. If a later call depends on an earlier one, `await` them sequentially.

`taskSync`, `streamSync`, and `eventSync` automatically mark synchronous waits and unwind in nesting order. When both peers support it, independent async requests arriving during a wait are deferred until normal dispatch resumes. Async replies are matched immediately, and their completion callbacks also run during normal dispatch. Same-chain sync re-entry callbacks must reply before returning; the SDK propagates the causality ID automatically. While waiting synchronously, sync requests from other chains receive a `Busy` error reply before reaching listeners. Callers never need to set or copy `Sync`.

A host supports at most 64 concurrent nested synchronous wait frames locally. A 65th call to `taskSync`, `streamSync`, or `eventSync` returns `null` before sending. Existing calls continue unwinding normally, and the same connection remains usable afterward.

On disconnect, `listClients()` excludes the connection immediately. After the sync stack unwinds, matched async replies and failure callbacks for pending requests are dispatched before subscription End events and `onClose`. `clientInfo(clientId)` remains valid throughout those callbacks and is removed only after `onClose` returns. With Promises, `then` and `await` continuations run on the JS microtask queue, so snapshot identity info ahead of time if needed.

## Usage Example

```ts
import { runtimeHost, RuntimeEnvelopeCtrl } from "@rapidlink/host";

runtimeHost.on({
    onTask: (clientId, envelope) => {
        if ((envelope.ctrl & RuntimeEnvelopeCtrl.ExpectReply) !== 0) {
            runtimeHost.reply({
                clientId,
                taskId: envelope.id,
                seq: envelope.seq,
                payload: new Uint8Array(0),
            });
        }
    },
});

runtimeHost.init({
    hostType: "my-node-host",
    metadata: JSON.stringify({ activeDoc: "assembly.step" }),
});
```

You can also attach per-connection listeners when handshakes complete. Each connection shares one `RuntimeAdapter`, and its listeners are removed automatically after the close callback returns. Global listeners still fire, so ensure only one handler replies to each request.

```ts
runtimeHost.onOpen(id => {
    const peer = runtimeHost.adapter(id);
    if (!peer) return;
    peer.onTask(({ id, seq, payload }) => {
        peer.reply({ taskId: id, seq, payload });
    });
});
```

The second parameter to `peer.taskSync({ flag, payload }, buffer)` is optional. When large enough, `reply.payload` references the active slice of `buffer` — process it before reusing the buffer. When omitted or too small, an independent reply is returned and the request is executed only once. Use separate buffers for nested callbacks, and check `reply.ctrl` for business errors.

> The package exports both the `RuntimeHost` class and the default `runtimeHost` singleton for symmetry with other host languages.

## Build and Test

```bash
npm ci
npm run native:macos:arm64
npm test
npm run test:pack
```

In the source repository, choose the `native:*` script for your target platform. Windows x64 and x86 use `native:win:x64` and `native:win:x86` (requiring matching Node headers and `node.lib`). Windows ARM64 can be built separately with `native:win:arm64`. From macOS or Windows, Zig cross-compilation supports `native:linux:x64`, `native:linux:arm64`, and `native:linux:x86` (Windows also requires Ninja).

The initial npm package ships native addons for macOS and Linux (x64, ARM64) and Windows (x64, x86, ARM64). Set `RAPIDLINK_PACKAGE_TARGETS` before publishing; checks verify filenames, actual binary architectures, and the complete platform list, rejecting missing or extra addons.

The loader picks `prebuilds/node_host_<platform>_<arch>_v1.0.0.node` matching the process architecture. On first load it validates ABI 1 and Envelope 1; rebuild the corresponding native addon if versions mismatch.

`test:pack` packs the npm tarball, installs it offline outside the repository, runs both `NodeNext` and `Bundler` type checks, and executes communication tests against the installed package. Publish workflows run this automatically. Because tests load only the current process architecture, verify each target platform separately before releasing multi-platform packages.
