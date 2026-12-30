# RapidLink Envelope

Runtime Envelope 的独立 CMake 子项目。模块只负责 48 字节定长 Envelope 头（头部长度通过 `envelope_header_size(version)` 查询）和不透明 payload 的编解码，不依赖 Rapidbuf 或具体业务协议。

V1 采用 48 字节小端包头。`seq` 后依次是 `uint64_t causalityId`（偏移 24）、`uint64_t reserved`（偏移 32）、`uint32_t flag`（偏移 40）和 `uint32_t payloadLen`（偏移 44）。消息类型 `Request`、`Response`、`Stream`、`Event`、`Cancel` 依次为 `1`、`2`、`3`、`4`、`5`。

| 控制位 | 数值 | 用途 |
| --- | --- | --- |
| `OPEN` | `0x0001` | 开流或订阅 |
| `END` | `0x0002` | 结束流或退订 |
| `ERROR` | `0x0004` | 错误回复，仅用于 `RESPONSE` |
| `SYNC` | `0x0008` | 发送方同步等待，必须同时设置 `EXPECT_REPLY` |
| `EXPECT_REPLY` | `0x0010` | 要求对端回复 |

仅请求、流和事件可以要求回复。双方声明支持 `syncFlag` 时，RapidLink SDK 自动为同步调用设置 `SYNC | EXPECT_REPLY`（`0x0018`）。异步请求需要回复时使用 `EXPECT_REPLY`（`0x0010`）。

C 接口通过 `envelope_payload_causality_id(data, len)` 读取包头中的 `causalityId`。

SDK 在独立调用时生成非零 `causalityId`，直接嵌套的同步调用沿用该值，回复回传原请求的值。`reserved` 由运行时置零。仅支持这一种 V1 布局，两端需同步更新。

## CMake

作为子项目使用：

```cmake
set(ENVELOPE_BUILD_SHARED OFF)
set(ENVELOPE_BUILD_STATIC ON)
add_subdirectory(envelope)
target_link_libraries(app PRIVATE RapidLink::EnvelopeStatic)
```

默认构建静态库 `RapidLink::EnvelopeStatic`。需要单独动态库时可打开
`ENVELOPE_BUILD_SHARED`，对应 target 为 `RapidLink::Envelope`。

`host` 与 `client` 模块直接包含本目录的 `include/envelope.h`，既可随顶层 `CMakeLists.txt` 一起编译，也可单独构建：

```bash
cmake -S envelope -B build/envelope -DBUILD_TESTING=ON
cmake --build build/envelope --parallel
ctest --test-dir build/envelope --output-on-failure
```
