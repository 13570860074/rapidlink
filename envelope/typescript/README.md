English | [简体中文](./README.zh-CN.md)

# @rapidlink/envelope

`@rapidlink/envelope` is a **zero-dependency** pure TypeScript binary codec for RapidLink Envelope headers. It treats message payloads as opaque byte slices without coupling to FlatBuffers, `rapidbuf`, or application-level schemas, and is byte-level compatible with the native RapidLink Envelope C ABI (`envelope`).

Designed for modern browsers, Web Workers, Electron, Node.js (`>=18`), Deno, and Bun on little-endian platforms, it pairs ergonomic packet encoding/decoding with zero-allocation hot-path helpers for shared-memory and synchronous RPC channels.

## Features

- **Zero runtime dependencies**: Built directly over `Uint8Array` bitwise operations without `DataView`, `Buffer`, or Node-only APIs.
- **Envelope v1 only**. The first 4 bytes of the header contain the little-endian `uint32` version number `1` (`EEnvelopeProtoVersion.v1_0_0`).
- **Byte-compatible with native C ABI**: `v1_0_0` uses a 48-byte, 8-byte-aligned little-endian header (`version`, `type`, `ctrl`, `id`, `seq`, `causalityId`, `reserved`, `flag`, `payloadLen`).
- **Zero-allocation hot paths**: `writeEnvelopeHeader` writes headers directly into preallocated buffers, `readEnvelopePayload` validates headers and returns a borrowed payload view without allocating an `IEnvelope` object, and `encodeEnvelope` supports `reuseBuffer`.

## Installation

```bash
npm install @rapidlink/envelope
```

## Quick Start

```ts
import {
    EEnvelopeProtoVersion,
    EnvelopeCtrl,
    EnvelopeType,
    decodeEnvelope,
    encodeEnvelope,
    envelopeHeaderSize,
    envelopePayloadLen,
    envelopePayloadVersion,
    readEnvelopePayload,
    writeEnvelopeHeader,
} from "@rapidlink/envelope";

// 1. Standard encode & decode
const packet = encodeEnvelope({
    version: EEnvelopeProtoVersion.v1_0_0,
    type: EnvelopeType.Request,
    ctrl: EnvelopeCtrl.ExpectReply,
    id: 1,
    flag: 1001,
    payload: Uint8Array.of(0xaa, 0xbb, 0xcc),
});

if (packet !== null) {
    const decoded = decodeEnvelope(packet);
    console.log(decoded?.id, decoded?.payload); // 1, Uint8Array(3) [ 170, 187, 204 ]
}

// 2. Zero-allocation synchronous hot path
const sharedBuf = new Uint8Array(4096);
const payload = Uint8Array.of(1, 2, 3, 4);
const headerSize = envelopeHeaderSize(); // 48 for v1_0_0
sharedBuf.set(payload, headerSize);

if (writeEnvelopeHeader(sharedBuf, EnvelopeType.Response, EnvelopeCtrl.None, 7, 0, 1001, payload.byteLength)) {
    const replyPayload = readEnvelopePayload(sharedBuf, headerSize + payload.byteLength, EnvelopeType.Response, 7);
    console.log(replyPayload); // Uint8Array(4) [ 1, 2, 3, 4 ] (borrowed subarray)
}

// 3. Stream framing peek from partial chunks
function peekFrameSize(chunk: Uint8Array): number {
    if (chunk.byteLength < 4) return 0; // Need at least 4-byte version prefix
    if (envelopePayloadVersion(chunk) !== EEnvelopeProtoVersion.v1_0_0) return -1;
    if (chunk.byteLength < headerSize) return 0; // Incomplete header
    return headerSize + envelopePayloadLen(chunk);
}
```

## Wire Layout & Semantics

### Version Prefix & `v1_0_0` Header (48 Bytes, Little-Endian)

`envelopeHeaderSize()` returns `48`, including the 4-byte version field. The payload starts at offset `48`. The total frame size is `48 + payloadLen` bytes.

| Offset | Size | Field | Type | Description |
| :--- | :--- | :--- | :--- | :--- |
| `0` | `4` | `version` | `uint32` | Protocol version (`EEnvelopeProtoVersion.v1_0_0 = 1`) |
| `4` | `2` | `type` | `uint16` | Message category (`EnvelopeType`) |
| `6` | `2` | `ctrl` | `uint16` | Orthogonal control bitmask (`EnvelopeCtrl`) |
| `8` | `8` | `id` | `uint64` | Request, stream, or event correlation ID |
| `16` | `8` | `seq` | `uint64` | Frame sequence number (`0` for unary requests; echoed on replies) |
| `24` | `8` | `causalityId` | `uint64` | Call chain assigned by the runtime (unsigned `bigint`) |
| `32` | `8` | `reserved` | `uint64` | Reserved. The runtime sends zero. |
| `40` | `4` | `flag` | `uint32` | Application/business command flag (`0..0xffffffff`) |
| `44` | `4` | `payloadLen` | `uint32` | Byte length of the opaque payload immediately following the header |

### Valid `EnvelopeType` & `EnvelopeCtrl` Combinations

Encoding and decoding strictly enforce protocol invariants and return `null` (or `false` for `writeEnvelopeHeader`) on invalid combinations:

- `EnvelopeCtrl.ExpectReply` (`0x0010`) requests a reply. Combined with `Sync`, its value is `0x0018`.
- `EnvelopeCtrl.Sync` (`0x0008`) indicates a blocked sender. It requires `ExpectReply` on a request, stream or event. RapidLink SDKs set it automatically when both peers advertise `syncFlag` during the handshake.
- **`EnvelopeType.Request` (`1`)**: `Open` and `End` bits are forbidden. When `ExpectReply` is set, `id` must be non-zero (`id === 0` is allowed only for fire-and-forget notifications with `ctrl === None`).
- **`EnvelopeType.Response` (`2`)** requires a non-zero `id`. Use `EnvelopeCtrl.None` for a successful response or `EnvelopeCtrl.Error` (`0x0004`) for an error response. Only responses may set the `Error` bit.
- **`EnvelopeType.Stream` (`3`) & `EnvelopeType.Event` (`4`)**: `id` must be non-zero; `Open` and `End` cannot be set simultaneously on the same frame (`ExpectReply` may combine with either `Open`, `None`, or `End`).
- **`EnvelopeType.Cancel` (`5`)**: `id` must be non-zero and `ctrl` must be `EnvelopeCtrl.None`.

`IWireEnvelope` extends `IEnvelope` with two optional `bigint` fields, `causalityId` and `reserved`. `decodeEnvelope` preserves all 64 bits. `encodeEnvelope` and `writeEnvelopeHeader` write `0n` for omitted fields. The Host and Client SDKs manage them automatically.

### Numeric Bounds & Buffer Lifetimes

- **53-bit Safe Integer `id` / `seq`**: Wire `id` and `seq` occupy 64-bit unsigned integers, represented as JavaScript `number` in `0..Number.MAX_SAFE_INTEGER` (`2^53 - 1`). Non-integers, negative numbers, or unsafe integers are rejected. The field readers `envelopePayloadId` and `envelopePayloadSeq` return `0` for unsafe integers. Use `decodeEnvelope` to validate a complete frame.
- **Exact Frame Length**: `decodeEnvelope(bytes)` requires `bytes.byteLength === envelopeHeaderSize(version) + payloadLen`; truncated or over-long buffers return `null`. Use `readEnvelopePayload(bytes, byteLength, ...)` when reading a frame stored inside a larger reusable buffer.
- **Zero-Copy Borrowing**:
  - `decodeEnvelope(bytes).payload` and `readEnvelopePayload(...)` return `Uint8Array.subarray(...)` views backed by the input buffer.
  - `encodeEnvelope(input, reuseBuffer)` returns the original array on an exact fit or a view of the frame if the array is larger. It allocates a new array only when the buffer is missing or too small. Invalid fields return `null` and leave the buffer unchanged. Copy the frame before reusing its storage if you need to keep it.

## Scripts

```bash
npm run build
npm test
npm run pack:check
```

## License

Apache-2.0
