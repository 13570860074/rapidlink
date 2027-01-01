English | [简体中文](./README.zh-CN.md)

# RapidLink Envelope

This module handles only headers and opaque payloads. All four implementations can be used standalone without starting a Host or Client. The native Host, Client, and Node addons continue to link the C++ static library, while C# and Python bindings receive business messages directly from the runtime. The TypeScript Client retains its existing cross-channel scheduling and raw-frame interfaces.

## API

| Implementation | Full Encode | Decode (Borrowed Payload) | Write Header Only |
| --- | --- | --- | --- |
| [C++](include/envelope.h) | `envelope_encode` | `envelope_decode` | `envelope_encode_header` |
| [C#](csharp/Envelope.cs) | `Encode` | `TryDecode` | `TryWriteHeader` |
| [Python](python/rapidlink_envelope/__init__.py) | `encode` | `decode` | `write_header` |
| [TypeScript](typescript/README.md) | `encodeEnvelope` | `decodeEnvelope` | `writeEnvelopeHeader` |

Full encoding requires `48 + payloadLen` bytes. When a caller-provided buffer is large enough it is reused in place; when omitted or too small, a new frame buffer is allocated. Source payloads may overlap the destination. Invalid fields are rejected before any bytes are written.

Use only the active slice returned for sending or decoding. When the buffer is larger than the frame, retain the original buffer for the next reuse. Decoding requires exactly one frame; the returned payload borrows the input and must be copied if retained across buffer reuse.

### C and C++

C++ `envelope_encode(&message, data, &written)` accepts `nullptr` or an array allocated with `new uint8_t[]`. Set `written` to the buffer capacity before each call; on success it holds the encoded frame length. When growing, the encoder releases the old array, and the caller eventually frees it with `delete[] data`.

In pure C or with fixed buffers, call `envelope_encode_header` to write the 48-byte header, then send the header and raw payload in two segments. For a single contiguous frame, verify capacity first and place the payload immediately after the header.

### Python

Run `python3 -m pip install ./envelope/python` from the repository root, or copy the entire `rapidlink_envelope/` directory directly. Requires Python 3.8+ and uses only the standard library.

```python
from rapidlink_envelope import EnvelopeCtrl, EnvelopeHeader, EnvelopeType, encode, decode

header = EnvelopeHeader(EnvelopeType.REQUEST, id=7, flag=42, ctrl=EnvelopeCtrl.EXPECT_REPLY)
buffer = bytearray(256)
frame = encode(header, b"ping", buffer)
result = decode(frame)
if result is not None:
    received, payload = result
    assert received.id == 7 and payload == b"ping"
```

Reusing a buffer returns a writable `memoryview`; omitting it or passing a buffer that is too small returns a new `bytearray`. Pass a contiguous writable `memoryview` to specify an offset.

### C#

Reference `csharp/RapidLink.Envelope.csproj` (.NET Standard 2.0, 2.1, and .NET 8), or include `Envelope.cs` in a project supporting C# 8, `Span<T>`, and `BinaryPrimitives`. Enable nullable reference types when compiling from source.

.NET Framework 4.8 plugins can reference `RapidLink.Envelope` via NuGet (targeting .NET Standard 2.0) and deploy `System.Memory` and its transitive dependencies alongside the plugin. The other two targets use built-in framework APIs.

```csharp
using System;
using RapidLink.Envelope;

var header = new EnvelopeHeader(EnvelopeType.Request, 7, flag: 42, ctrl: EnvelopeCtrl.ExpectReply);
var buffer = new byte[256];
ReadOnlySpan<byte> data = stackalloc byte[] { 0x70, 0x69, 0x6e, 0x67 };
var frame = EnvelopeCodec.Encode(header, data, buffer);
if (EnvelopeCodec.TryDecode(frame.AsSpan(), out var received, out var payload))
{
    Console.WriteLine(received.Id);
    Console.WriteLine(payload.Length);
}
```

Without a buffer, `Encode(header, data)` returns a new `byte[]`. When given an array, it returns an `ArraySegment<byte>` whose `Array` can be reused for the next frame. For fixed storage such as a stack buffer, `Encode(header, data, span, out int written)` returns `false` with `written = 0` and leaves the destination unchanged if fields are invalid or space is insufficient.

For segmented arrival, `TryReadHeader` and `read_header` validate the header and return the declared length first. Enforce an application payload limit before allocating receive storage, and decode only after the full frame arrives.

## Wire Format

On the wire, `id` and `seq` are unsigned 64-bit integers. For TypeScript interoperability, limit both to `2^53 - 1`; TypeScript rejects frames above that range. C++, Python, and C# support the full 64-bit range. `causalityId` and `reserved` preserve all 64 bits across all four implementations (TypeScript uses `bigint`).

Only **Envelope v1** is supported. The little-endian header is fixed at **48 bytes**, starting with version `1`. Calling `envelope_header_size(1)` or `envelope_header_size(0)` returns `48`; any other argument returns `0`. Argument `0` queries the default version and must not be written into a frame's version field.

After `seq`, the header contains `uint64_t causalityId` (offset 24), `uint64_t reserved` (offset 32), `uint32_t flag` (offset 40), and `uint32_t payloadLen` (offset 44). The payload begins at offset 48. Message types `Request`, `Response`, `Stream`, `Event`, and `Cancel` are `1`, `2`, `3`, `4`, and `5` respectively.

| Control Bit | Value | Purpose |
| --- | --- | --- |
| `OPEN` | `0x0001` | Open a stream or subscribe |
| `END` | `0x0002` | End a stream or unsubscribe |
| `ERROR` | `0x0004` | Error reply (only valid on `RESPONSE`) |
| `SYNC` | `0x0008` | Sender is blocked waiting synchronously; requires `EXPECT_REPLY` |
| `EXPECT_REPLY` | `0x0010` | Requests a reply from the peer |

Only requests, streams, and events may request a reply. When both peers advertise `syncFlag`, RapidLink SDKs automatically set `SYNC | EXPECT_REPLY` (`0x0018`) for synchronous calls. Asynchronous calls requesting a reply use `EXPECT_REPLY` (`0x0010`).

The C API reads `causalityId` via `envelope_payload_causality_id(data, len)`.

SDKs generate a non-zero `causalityId` for independent calls, propagate it through direct nested synchronous calls, and echo the request value on replies. `reserved` is zeroed by the runtime.

## CMake

As a subdirectory:

```cmake
add_subdirectory(envelope)
target_link_libraries(app PRIVATE RapidLink::EnvelopeStatic)
```

This module builds the static library `RapidLink::EnvelopeStatic`.

The `host` and `client` modules include `include/envelope.h` directly and can be built either from the top-level `CMakeLists.txt` or standalone:

```bash
cmake -S envelope -B build/envelope -DBUILD_TESTING=ON
cmake --build build/envelope --parallel
ctest --test-dir build/envelope --output-on-failure
```

From the repository root, run `npm --prefix envelope/typescript test` to verify TypeScript. CTest runs C++ tests by default and adds Python or .NET 8 tests when those toolchains are detected. All four implementations read the [v1 fixtures](tests/fixtures/v1.txt) and verify identical fields and raw bytes. `wide-*` verifies TypeScript's integer precision boundary, and fixtures prefixed with `!` must be rejected by every implementation.

## Standalone Package Checks

Release versions for the three standalone packages are maintained in `typescript/package.json`, `python/pyproject.toml`, and `csharp/RapidLink.Envelope.csproj`. Version bumps do not change the wire format. Run the commands below from the repository root (`build`, `twine`, and `mypy` are required for Python; .NET 8 SDK for C#).

```sh
npm --prefix envelope/typescript ci
npm --prefix envelope/typescript test
npm --prefix envelope/typescript run test:pack
python3 -m build --outdir build/packages envelope/python
python3 -m twine check --strict build/packages/*.whl build/packages/*.tar.gz
dotnet pack envelope/csharp/RapidLink.Envelope.csproj -c Release -o build/packages
```

After installing the wheel into an isolated virtual environment, run `python -I envelope/tests/test_envelope.py` and `python -m mypy --strict -p rapidlink_envelope` to verify the installed codec and typing metadata.

The NuGet package includes XML doc comments, with debug symbols emitted separately as `.snupkg`. Windows CI restores .NET Framework 4.8 and .NET 8 consumer projects from the local candidate package and runs the shared wire-format fixtures and buffer checks on both.

The npm tests create and clean up temporary projects automatically. The commands above only build or verify local artifacts and do not publish to any registry.
