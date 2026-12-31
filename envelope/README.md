# RapidLink Envelope

本模块是独立的 CMake 子项目，只负责编解码 Envelope 包头和不透明载荷，不依赖 Rapidbuf 或具体业务协议。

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
