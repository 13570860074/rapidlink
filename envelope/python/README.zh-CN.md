[English](./README.md) | 简体中文

# rapidlink-envelope

面向 Python 3.8 及以上版本的独立 RapidLink Envelope v1 编解码器，仅依赖标准库。包内包含内联类型标注与 PEP 561 `py.typed` 标记。固定 48 字节小端序包头后接不透明字节载荷。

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

- 未传缓冲区或缓冲区容量不足时，`encode(header, payload, buffer=None)` 返回新的 `bytearray`，原缓冲区保持不变。
- 传入 `bytearray` 或连续可写的 `memoryview` 即可复用存储。返回的 `memoryview` 恰好覆盖一帧，请保留原始缓冲区供后续调用使用。
- `decode` 要求输入恰好为一帧，格式有误时返回 `None`。返回的载荷是借用视图；如需在复用缓冲区后保留，请使用 `bytes(payload)` 复制。
- `read_header` 与 `write_header` 单独处理包头。分配空间前，请先对照业务上限检查声明的载荷大小。
- 如需与 TypeScript 互通，请将 `id` 与 `seq` 保持在 `0` 到 `2**53 - 1` 范围内。线格式本身支持无符号 64 位整数。

基于 Apache-2.0 许可证发布。
