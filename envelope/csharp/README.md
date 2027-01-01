English | [简体中文](./README.zh-CN.md)

# RapidLink.Envelope

Standalone Envelope v1 codec for .NET Standard 2.0, .NET Standard 2.1 and .NET 8. The wire format uses a fixed 48-byte little-endian header followed by an opaque payload. No native library or running Host is required.

For .NET Framework 4.8, install `RapidLink.Envelope` via NuGet. The .NET Standard 2.0 build depends on `System.Memory`. Deploy its dependencies alongside the plugin. The other targets use the platform's built-in span APIs.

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

- `Encode(header, data)` returns a new byte array. `Encode(header, data, buffer)` returns an `ArraySegment<byte>` covering exactly one frame. It reuses the array when it fits and allocates a new array otherwise. Keep `frame.Array` for the next call.
- For fixed storage such as a stack buffer, `Encode(header, data, span, out int written)` returns false with zero bytes written if the header is invalid or the span is too small. The destination stays unchanged.
- `TryDecode` accepts exactly one frame. The payload borrows the input. Call `ToArray()` before reusing the input if you need to keep the payload.
- `TryReadHeader` and `TryWriteHeader` work with the header alone. Apply your own payload size limit before allocating a receive buffer.
- For TypeScript interoperability, limit `Id` and `Seq` to `2^53 - 1` or less. The wire format supports unsigned 64-bit values.

Licensed under Apache-2.0.
