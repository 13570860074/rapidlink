[English](./README.md) | 简体中文

# RapidLink.Envelope

面向 .NET Standard 2.0、.NET Standard 2.1 与 .NET 8 的独立 Envelope v1 编解码器。线格式使用固定 48 字节小端序包头，后接不透明载荷。无需原生库或正在运行的 Host。

对于 .NET Framework 4.8，请通过 NuGet 安装 `RapidLink.Envelope`。.NET Standard 2.0 目标依赖 `System.Memory`，部署插件时请一并带上其依赖项。其余目标使用平台内置的 Span API。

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

- `Encode(header, data)` 返回新的字节数组。`Encode(header, data, buffer)` 返回恰好覆盖一帧的 `ArraySegment<byte>`：缓冲区足够时直接复用，否则分配新数组。请保留 `frame.Array` 供下次调用使用。
- 对于栈缓冲区等固定存储，`Encode(header, data, span, out int written)` 在包头非法或 `span` 容量不足时返回 `false`，`written` 为 0，目标缓冲区保持不变。
- `TryDecode` 要求输入恰好为一帧。载荷借用输入缓冲区；如需在复用输入后保留载荷，请先调用 `ToArray()`。
- `TryReadHeader` 与 `TryWriteHeader` 仅处理包头。分配接收缓冲区前，请先根据业务限制校验载荷大小。
- 如需与 TypeScript 互通，请将 `Id` 与 `Seq` 限制在 `2^53 - 1` 及以内。线格式本身支持无符号 64 位整数。

基于 Apache-2.0 许可证发布。
