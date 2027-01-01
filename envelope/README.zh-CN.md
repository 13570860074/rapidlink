[English](./README.md) | 简体中文

# RapidLink Envelope

本模块只处理包头和不透明载荷。四种实现可以单独使用，无需启动 Host 或 Client。原生 Host、Client 和 Node 扩展继续链接 C++ 静态库，C# 和 Python 业务绑定直接接收运行时提供的业务消息。TypeScript Client 原有的跨通道调度和原始帧接口保持不变。

## 接口

| 实现 | 完整编码 | 解码并借用载荷 | 只写包头 |
| --- | --- | --- | --- |
| [C++](include/envelope.h) | `envelope_encode` | `envelope_decode` | `envelope_encode_header` |
| [C#](csharp/Envelope.cs) | `Encode` | `TryDecode` | `TryWriteHeader` |
| [Python](python/rapidlink_envelope/__init__.py) | `encode` | `decode` | `write_header` |
| [TypeScript](typescript/README.zh-CN.md) | `encodeEnvelope` | `decodeEnvelope` | `writeEnvelopeHeader` |

完整编码需要 `48 + 载荷字节数` 字节。调用方传入的缓冲区容量足够时原地复用，未传或容量不足时才分配新的帧缓冲区。源载荷可以与目标重叠。非法字段会在写入前被拒绝。

发送或解码时只使用本次返回的有效区间。缓冲区大于帧长时，保留原缓冲区供下次复用。解码要求输入恰好是一帧，返回的载荷借用输入，若需长期保留应在下次复用前复制。

### C 和 C++

C++ 的 `envelope_encode(&message, data, &written)` 接收 `nullptr` 或由 `new uint8_t[]` 分配的数组。每次调用前把 `written` 设为实际容量，成功后它表示本帧长度。扩容时编码器会释放旧数组，最后由调用方 `delete[] data`。

纯 C 或使用固定缓冲区时，可用 `envelope_encode_header` 写入 48 字节包头，再将包头和原始载荷分段发送。若需要连续的整帧，调用方应先确认容量足够，再将载荷放在包头之后。

### Python

在仓库根目录执行 `python3 -m pip install ./envelope/python`，也可以单独复制整个 `rapidlink_envelope/` 目录。Python 3.8 及以上可用，只依赖标准库。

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

复用时返回可写的 `memoryview`，未传缓冲区或容量不足时返回独立的 `bytearray`。可传入连续可写的 `memoryview` 来指定偏移。

### C#

引用 `csharp/RapidLink.Envelope.csproj`（.NET Standard 2.0、2.1 和 .NET 8），或将 `Envelope.cs` 加入支持 C# 8、`Span<T>` 和 `BinaryPrimitives` 的项目。直接编入源码时需启用可空引用类型。

.NET Framework 4.8 插件可通过 NuGet 引用 `RapidLink.Envelope`，使用 .NET Standard 2.0 目标，部署插件时一并带上 `System.Memory` 和传递依赖。其他两个目标使用框架内置实现。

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

未传缓冲区时 `Encode(header, data)` 返回独立的 `byte[]`。传入数组时返回 `ArraySegment<byte>`，其 `Array` 可供下一帧复用。对栈内存等固定空间，`Encode(header, data, span, out int written)` 在字段非法或容量不足时返回 `false`，`written` 为 0，目标不变。

处理分段到达的数据时，`TryReadHeader` 和 `read_header` 可以先校验包头并读取声明的长度。分配接收区前应限制业务允许的最大帧长，收齐后再解码整帧。

## 线格式

`id` 和 `seq` 在线上均为无符号 64 位。与 TypeScript 互通时两者最大为 `2^53 - 1`，超过此范围的帧会被 TypeScript 拒绝。C++、Python 和 C# 支持完整的 64 位范围。`causalityId` 和 `reserved` 在四端都保留全部 64 位，TypeScript 使用 `bigint`。

仅支持 **Envelope v1**。小端包头固定为 **48 字节**，前 4 字节为版本号 `1`。调用 `envelope_header_size(1)` 或 `envelope_header_size(0)` 均返回 `48`，其他参数返回 `0`。参数 `0` 表示查询默认版本，不能写入帧的版本字段。

`seq` 后依次是 `uint64_t causalityId`（偏移 24）、`uint64_t reserved`（偏移 32）、`uint32_t flag`（偏移 40）和 `uint32_t payloadLen`（偏移 44）。载荷从偏移 48 开始。消息类型 `Request`、`Response`、`Stream`、`Event`、`Cancel` 依次为 `1`、`2`、`3`、`4`、`5`。

| 控制位 | 数值 | 用途 |
| --- | --- | --- |
| `OPEN` | `0x0001` | 开流或订阅 |
| `END` | `0x0002` | 结束流或退订 |
| `ERROR` | `0x0004` | 错误回复，仅用于 `RESPONSE` |
| `SYNC` | `0x0008` | 发送方同步等待，必须同时设置 `EXPECT_REPLY` |
| `EXPECT_REPLY` | `0x0010` | 要求对端回复 |

仅请求、流和事件可以要求回复。双方声明支持 `syncFlag` 时，RapidLink SDK 自动为同步调用设置 `SYNC | EXPECT_REPLY`（`0x0018`）。异步请求需要回复时使用 `EXPECT_REPLY`（`0x0010`）。

C 接口通过 `envelope_payload_causality_id(data, len)` 读取包头中的 `causalityId`。

SDK 在独立调用时生成非零 `causalityId`，直接嵌套的同步调用沿用该值，回复回传原请求的值。`reserved` 由运行时置零。

## CMake

作为子项目使用：

```cmake
add_subdirectory(envelope)
target_link_libraries(app PRIVATE RapidLink::EnvelopeStatic)
```

本模块构建静态库 `RapidLink::EnvelopeStatic`。

`host` 与 `client` 模块直接包含本目录的 `include/envelope.h`，既可随顶层 `CMakeLists.txt` 一起编译，也可单独构建：

```bash
cmake -S envelope -B build/envelope -DBUILD_TESTING=ON
cmake --build build/envelope --parallel
ctest --test-dir build/envelope --output-on-failure
```

在仓库根目录运行 `npm --prefix envelope/typescript test` 验证 TypeScript。CTest 默认运行 C++ 测试，检测到 Python 3.8+ 或 .NET 8 SDK 后会加入对应语言的测试。四种实现都读取 [v1 样本](tests/fixtures/v1.txt)，按相同的字段和原始字节校验编解码结果。`wide-*` 用于验证 TypeScript 的精度边界，`!` 开头的样本要求全部实现拒绝。

## 独立包检查

三个独立包的发布版本分别在 `typescript/package.json`、`python/pyproject.toml` 和 `csharp/RapidLink.Envelope.csproj` 维护。版本升级不改变线格式。以下命令在仓库根目录执行，Python 环境需要安装 `build`、`twine` 和 `mypy`，C# 测试使用 .NET 8 SDK。

```sh
npm --prefix envelope/typescript ci
npm --prefix envelope/typescript test
npm --prefix envelope/typescript run test:pack
python3 -m build --outdir build/packages envelope/python
python3 -m twine check --strict build/packages/*.whl build/packages/*.tar.gz
dotnet pack envelope/csharp/RapidLink.Envelope.csproj -c Release -o build/packages
```

在独立虚拟环境安装 wheel 后，执行 `python -I envelope/tests/test_envelope.py` 和 `python -m mypy --strict -p rapidlink_envelope` 验证安装后的编解码器和类型信息。

NuGet 包包含 XML 注释，调试符号单独输出为 `.snupkg`。Windows CI 从本地候选包还原 .NET Framework 4.8 和 .NET 8 消费项目，分别运行同一套线格式样本与缓冲区测试。

npm 测试会自动创建并清理临时项目。上面的命令只构建或检验本地文件，不上传到包仓库。
