English | [简体中文](./CHANGELOG.zh-CN.md)

# RapidLink Changelog

## 2027-01-02 · npm (UTC)

### @rapidlink/host 1.0.2 and @rapidlink/client 1.0.2

- Host & Common C++: Added a 16-slot fixed array fast path in `FEvent` for small event IDs, deferred listener snapshot release in `ListenerRegistry` to avoid atomic `shared_ptr` refcount traffic during dispatch, an 8-slot inline inbound reply table and single-client lookup cache in `FTaskManager`, and single-pass header assignment in `envelope_decode`.
- Client C++ & TypeScript: Added 4-integer-arg `sendInlineSyncFast` for small payloads (`<= 4,080 B`), scatter-gather zero-intermediate-copy `sendRequestSyncFast` (`sendPayloadSync`) with direct `destBuf`/`replyBuf` payload delivery, non-atomic main-thread `AliveFlag`/`AliveRef` liveness guards, single-client service/reply caches, fast `acquireSyncFast`/`releaseSyncFast`, and 32-bit word causality IDs preserving plain V8 object shape (with graceful fallback for older native prebuilds).

## 2027-01-01 · npm (UTC)

### @rapidlink/host 1.0.1 and @rapidlink/client 1.0.1

- On Windows, Host and Client now use acquire loads to read shared-memory sequence numbers and wait flags. Writes retain the full memory barrier. The native ABI and Envelope wire format remain at v1.
- Updated the Windows x64, x86 and ARM64 addons. Both packages now include English and Simplified Chinese READMEs.

## 2026-12-31 · npm (UTC)

### @rapidlink/envelope 1.2.0

- Compared to 1.1.0, `encodeEnvelope` returns the caller's `Uint8Array` directly when the buffer fits the frame exactly, avoiding an extra view object. When the buffer is larger, it returns only the active slice; when too small, it allocates a new frame buffer.
- Consumer installation tests isolate ambient types from parent directories and cover both `NodeNext` and `Bundler` module resolution.

### @rapidlink/host 1.0.0 and @rapidlink/client 1.0.0

- Both npm packages bundle seven native addons covering Windows (x64, x86, ARM64) as well as macOS and Linux (x64, ARM64).
- Client depends on `@rapidlink/envelope@^1.2.0`.
- Host and Client share the C++ transport core. Subscribing to the same event reuses the underlying subscription, with business callbacks managed via `subscribe` and `unsubscribe`.
- Fixed strict comparison operators in the WASM Host inline JavaScript and preserved the UTF-8 conversion helper required by metadata callbacks. The Worker script generator validates custom export names.
- Both npm packages ship license and third-party notices at the package root, along with unminified JavaScript and source maps.

## Unreleased

### RapidLink.Envelope 1.0.0 (NuGet)

- Provides assemblies for .NET Standard 2.0, .NET Standard 2.1, and .NET 8. Only .NET Standard 2.0 depends on `System.Memory` for consumers such as .NET Framework 4.8.
- Includes XML documentation comments, nullable reference annotations, and a separate debug symbols package.

### rapidlink-envelope 1.0.0 (PyPI)

- Ships a Python package with `py.typed`, preserving the `import rapidlink_envelope` import path. When deploying from source, copy the entire `rapidlink_envelope/` directory.
