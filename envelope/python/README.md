English | [简体中文](./README.zh-CN.md)

# rapidlink-envelope

Standalone RapidLink Envelope v1 codec for Python 3.8 and later. It uses only the standard library.
The package includes inline type hints and a PEP 561 `py.typed` marker.
The 48-byte little-endian header is followed by an opaque byte payload.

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

- `encode(header, payload, buffer=None)` returns a new `bytearray` when the buffer is absent or too small. A short buffer stays unchanged.
- Pass a `bytearray` or a contiguous writable `memoryview` to reuse storage. The returned `memoryview` covers exactly one frame. Keep the original buffer for subsequent calls.
- `decode` accepts exactly one frame and returns `None` on malformed input. The payload is a borrowed memoryview. Use `bytes(payload)` to keep it after reusing the buffer.
- `read_header` and `write_header` handle the header separately. Check the declared size against your application's limit before allocating space.
- For TypeScript interoperability, keep `id` and `seq` in the range 0 through `2**53 - 1`. The wire format supports unsigned 64-bit values.

Licensed under Apache-2.0.
