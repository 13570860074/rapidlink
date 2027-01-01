English | [简体中文](./README.zh-CN.md)

# RapidLink Shared Implementation

`RapidLink::Common` is a CMake `INTERFACE` target compiled directly into both the Host and native Client binaries. It is pulled in automatically whenever either side is built. The public SDKs and Envelope C ABI remain independent.

| Module or File | Shared by Both Ends | Per-End Responsibility |
| --- | --- | --- |
| [task](task/task-manager.h) | Task IDs, causality chains, sync call stack, async results, streams, events, and cancellation | Each end provides `task-platform.h` and its wait loop. Host allocates even IDs; Client allocates odd IDs. |
| [dispatch](dispatch/listeners.h) | Native callback snapshots, exception replies, external wakeup, and shared Python / C# binding helpers | Host may attach to the platform main loop. Native Client is driven by `poll`; the Node addon is driven by libuv. |
| [shared-memory](shared-memory/native-layout.h) | Windows and POSIX slot layout, wait flags, notification states, and naming suffixes | Host creates the mapping; Client opens it. Each side implements its own atomics, waits, and wakeups. WASM uses a separate multi-slot layout. |
| [host-registry](host-registry/host-registry-reader.h) | Directory resolution, record encode/decode, lock paths, enumeration, cleanup, and sorting | The [Host writer](../host/src/host-manager/host-registry-writer.h) creates the directory, publishes records, holds liveness locks, and unregisters. |
| [protocol](protocol/handshake.h) | Control frame flags, handshake capabilities, host info, metadata encoding, and size limits | Each side drives its own handshake flow and connection state. The TypeScript browser build compiles independently. |
| [wire-frame.h](protocol/wire-frame.h) | Native shared-memory version and frame-length validation, distinguishing partial frames from unrecoverable header errors | Browser and WASM client limits are maintained in [wire-limits.ts](../client/typescript/src/wire-limits.ts). |
| [sync-limits.h](sync-limits.h) | Native synchronous nesting limit of 64 levels | Host and Client track local call depth independently. TypeScript tracks depth per JS thread in [TaskManager](../client/typescript/src/task/task.manager.ts). |

`RapidLink::Tasks` is a CMake `INTERFACE` target providing C++ source files. Host and standalone Client shared libraries each compile those files separately without loading one another. The Node Client keeps its raw-frame API and TypeScript scheduler so a single JS thread can mix native, browser, and WASM channels. Its native waits share [FTaskCallStack](task/task-call-stack.h) reply-matching and cancellation logic with both C ABIs.

## Compatibility Verification

- The [native layout](shared-memory/native-layout.h) enforces size, alignment, and field offsets with `static_assert`. The full mapping is 2,097,664 bytes. The [single-slot capacity and frame limit](protocol/wire-limits.h) are 1 MiB and 64 MiB respectively, both including the 48-byte Envelope v1 header. Payloads exceeding 1,048,528 bytes are fragmented, supporting up to 67,108,816 bytes of payload per frame.
- [Host tests](../host/tests/runtime-sdk-test.cpp) cover discovery list JSON field ordering, handshake capability defaults, binary metadata, and size limits. Registry records require valid ports and process IDs, and handshakes preserve compatibility rules for optional fields.
- After modifying the wire format, run the [native and SDK tests](../README.md#standalone-builds-and-testing) and the [client integration tests](../client/README.md) to verify that Host and Client complete connection setup, synchronous calls, and bidirectional wakeups.
