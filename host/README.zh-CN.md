[English](./README.md) | 简体中文

# RapidLink Host (`host/`)

`host/` 提供原生与 WASM 宿主运行时。C 使用函数接口，C++、Node.js、Python 和 C# 使用 `RuntimeHost` 封装。C# 与 Client 共用 `RuntimeEndpoint.cs`。

- `include/`：宿主公开头文件，包含纯 C ABI 契约头 `include/runtime-sdk.h`（31 个业务与运行时函数）与 C++ 面向对象封装头 `include/runtime-sdk.hpp`（静态链接与 `runtime-sdk-cpp.h` 动态加载双模式通用）；
- `src/`：核心实现（同端口 WebSocket + HTTP 服务端、`FHostManager` 本地文件句柄锁宿主表与宿主发现服务、每连接独占 Fast Track 共享内存通道、任务/流/事件调度，`src/node-binding/` 隔离 `runtime_node` N-API 绑定）；
- `loader/`：`c/` 与 `cpp/` 动态加载器，面向旧版工具链按需加载动态库；
- `csharp/`、`python/`、`typescript/`：平级多语言宿主绑定（`RuntimeHost` in `RuntimeSdk.cs`、`RuntimeHost` in `runtime_sdk.py`、`@rapidlink/host` 及 `./wasm` Worker 宿主引导器）；
- `tests/`：C99/C++98 头文件跨位数布局检查、C/C++ 动态加载器、Python `ctypes` 与 C# 端到端集成测试（TypeScript N-API 测试位于 `typescript/test/`）。

## ABI v1 使用约定

加载器启动时校验 ABI v1、Envelope v1 和本端必需的导出。任务、流和事件的异步接口直接接收回调函数指针。传入 `NULL` 时，普通回复由 `onReply` 处理。

同步调用失败时，结果指针、计数和回复字段会清空。`data`、`capacity` 仍归调用方，复用前要释放上次返回的独立结果。Python 与 C# 的版本查询在关闭后仍返回加载时的值。需要记录回调异常时，可设置 Python 的 `on_callback_error` 或 C# 的 `CallbackError`。报告函数在原回调线程执行，唤醒回调可能来自后台线程。

枚举宿主时只释放返回的数组首地址一次，元素中的字符串和元数据随数组一起释放。

```c
runtime_host_info_t *items = NULL;
uint32_t count = 0;
if (runtime_list_hosts(&items, &count) && items != NULL) {
    /* 在此使用 items[0] 到 items[count - 1]。 */
    runtime_free(items);
}
```

## 核心发现与控制协议设计

1. **原生宿主端口选择、同端口 WebSocket 与 HTTP 服务、本地文件锁宿主表**
   - 启动时读取一次在线宿主表，从 `12500` 向上查找，跳过已注册端口。最多尝试监听 30 个候选端口，到 `65535` 为止。第三方占用及并发启动时被抢占的候选端口均计入次数。所有候选端口都失败时，初始化返回失败。
   - 浏览器仅探测 `12500..12529`。其中任一宿主可返回同一注册目录内的在线宿主，包括监听在更高端口的宿主。
   - `FWebSocketServer` 优先将 `POST /.rapidlink/v1/wheel` 交给 `FHttpWheelServer` 处理浏览器同步长轮询，其余 HTTP 请求经 `FHostConnectionService::handleHttpMsg` 发出 `kConnect_HttpMsg` 事件。
   - WebSocket 单帧和 HTTP 单次请求体上限均为 64 MiB。浏览器上传多批信封时，中间批次使用 `POST /.rapidlink/v1/wheel?more=1`。宿主接收后立即返回 204，保留等待项和下行队列。最后一批使用常规轮询路径取回回复。
   - `FHostManager` 按平台与用户隔离路径（Windows `%TEMP%\rapidlink\hosts\<pid>-<port>.json`、Linux `$XDG_RUNTIME_DIR/rapidlink/hosts/<pid>-<port>.json`、macOS/POSIX `<TMPDIR|/tmp>/rapidlink-<uid>/hosts/<pid>-<port>.json`，可通过 `RAPIDLINK_RUNTIME_DIR` 覆盖）写入标准 JSON 记录并持有 OS 文件句柄存活锁（POSIX `flock` / Windows `LockFileEx`），支持最大 `256 KB` 自定义元数据 `metadata`、自身信息查询 `hostInfo` 以及宿主间相互发现 `listHosts`；
   - `FHostManager` 仅匹配并响应 `GET /.rapidlink/v1/hosts` 与 `/.rapidlink/v1/info`（附带 `Access-Control-Allow-Private-Network: true`）；除上述两个发现路由及 `/.rapidlink/v1/wheel` 外，其余 HTTP 路由保持开放供其他业务服务扩展；
   - WASM Worker 宿主通过 `globalThis.__rapidlinkOnHostMeta` 将 `hostType` 与 `metadata` 实时同步到主线程虚拟宿主注册表（虚拟端口 `100001+`）。
2. **零 `rapidbuf` 核心协议与任务类（`src/protocol/`）**：
   - 两端共享[宿主快照与元数据编解码](../common/protocol/host-info-json.h)和[注册表记录格式](../common/host-registry/host-record.h)。[注册文件写入和锁的生命周期](src/host-manager/host-registry-writer.h)由宿主管理。内部握手、宿主信息查询与共享内存通道升级按“一个任务一个类”声明在 `src/protocol/task.h` 与 `src/protocol/core/` 下（`FInitHostTask`、`FInitClientTask`、`FQueryHostInfoTask`、`FCreateFastChannelTask`、`FCloseFastChannelTask`），载荷统一使用标准 UTF-8 JSON，控制 `flag` 固定占用 `0xFFFF0001..0xFFFF0006`，业务层低段位 `flag`（`0..0xFFFEFFFF`）完全零占用。
   - `InitClient` 必须包含 `"protocol": "rapidlink"` 和 `"version": 1`，可选字段包括 `processId`、`metadata` 和 `metadataEncoding`。两端在握手时自动声明 `syncFlag` 能力。无参数的查询、创建和关闭通道请求使用 `{}`。
   - Native 共享内存通道按需唤醒。请求到达、积压时回复槽变为可写、连接关闭都会触发主线程处理。普通派发保留 200 µs 空闲探测窗口，每轮按批检查 2 ms 时间预算。到达预算后交还主线程，已有请求会重新调度。正在执行的业务回调不会被中断。外部主循环收到唤醒后需在宿主主线程调用 `runtime_poll()`。

## 业务消息

业务代码只需包含 `runtime-sdk.h` 或 `runtime-sdk.hpp`。回调和同步结果统一交付 `runtime_envelope_t`。请求、流和订阅用 `id` 标识，回复带回收到的 `id` 和 `seq`。取消时 `seq=0` 表示整个任务或流。业务控制位为 `RUNTIME_CTRL_NONE`、`OPEN`、`END`、`ERROR` 和 `EXPECT_REPLY`，其中后四项也使用 `RUNTIME_CTRL_` 前缀。

```c
static void RUNTIME_SDK_CALL on_task(void *userData, uint32_t clientId,
                                     const runtime_envelope_t *message)
{
    (void)userData;
    if (message->ctrl & RUNTIME_CTRL_EXPECT_REPLY) {
        runtime_reply_options_t reply = {
            clientId, message->id, message->seq, message->payloadLen, message->payload
        };
        runtime_reply(&reply);
    }
}
```

回调中的消息和载荷只在本次回调内有效。若要延迟处理，请保存回复键并复制需要保留的载荷。当 `runtime_is_in_sync_wait()` 为真时，需在当前回调内回复或取消。同步流和事件的独立回复用一次 `runtime_free` 释放。协议版本由 `runtime_envelope_version()` 或连接信息查询。

`runtime_sync_task(&options, &out)` 的输出类型为 `runtime_reply_buffer_t`。先清零 `out`，需要复用缓冲区时再设置 `out.data` 和 `out.capacity`。容量足够时，非空载荷直接写入调用方提供的空间。没有提供缓冲区或容量不足时返回独立的完整回复，原缓冲区不变，请求只执行一次。始终从 `out.reply` 读取结果，读完仅对非空的 `out.overflow` 调用一次 `runtime_free`。传 `NULL` 作为整个输出参数只等待任务完成。每个同步重入层都需要独立的输出区。

Host C ABI 为 v1。`runtime_envelope_t` 和 `runtime_event_item_t` 分别表示进程内的业务消息和事件订阅快照。运行时负责读写 [Envelope v1](../envelope/README.zh-CN.md) 的 48 字节包头。

## 公开 C API 接口（31 个函数）

```c
uint32_t           runtime_abi_version(void);
uint32_t           runtime_envelope_version(void);
runtime_sdk_bool_t runtime_init(const runtime_init_options_t *options);
runtime_sdk_bool_t runtime_init_external(const runtime_init_options_t *options, runtime_wakeup_callback_t onWakeup, void *userData);
void               runtime_destroy(void);
runtime_sdk_bool_t runtime_poll(void);
runtime_sdk_bool_t runtime_is_in_sync_wait(void);
runtime_sdk_bool_t runtime_is_fast_channel(uint32_t clientId);
runtime_sdk_bool_t runtime_host_info(runtime_host_info_t **outInfo);
runtime_sdk_bool_t runtime_list_hosts(runtime_host_info_t **outHosts, uint32_t *outCount);
runtime_sdk_bool_t runtime_client_info(uint32_t clientId, runtime_client_info_t **outInfo);
runtime_sdk_bool_t runtime_list_clients(runtime_client_info_t **outClients, uint32_t *outCount);
runtime_sdk_bool_t runtime_close_client(uint32_t clientId);

uint32_t           runtime_on(const runtime_callbacks_t *callbacks);
runtime_sdk_bool_t runtime_off(uint32_t listenerId);

uint64_t           runtime_task(const runtime_task_options_t *options);
uint64_t           runtime_async_task(const runtime_task_options_t *options, runtime_task_callback_t callback, void *userData);
runtime_sdk_bool_t runtime_sync_task(const runtime_task_options_t *options, runtime_reply_buffer_t *out);

uint64_t           runtime_stream(const runtime_stream_options_t *options);
runtime_sdk_bool_t runtime_async_stream(const runtime_stream_options_t *options, runtime_stream_callback_t callback, void *userData);
runtime_sdk_bool_t runtime_sync_stream(const runtime_stream_options_t *options, runtime_envelope_t **outReply);

uint32_t           runtime_event_count(uint32_t flag);
runtime_sdk_bool_t runtime_event_envelopes(uint32_t flag, runtime_event_item_t **outItems, uint32_t *outCount);
runtime_sdk_bool_t runtime_event(const runtime_event_options_t *options);
runtime_sdk_bool_t runtime_async_event(const runtime_event_options_t *options, runtime_event_callback_t callback, void *userData);
runtime_sdk_bool_t runtime_sync_event(const runtime_event_options_t *options, runtime_envelope_t **outReply);

runtime_sdk_bool_t runtime_reply(const runtime_reply_options_t *options);
runtime_sdk_bool_t runtime_reply_error(const runtime_reply_options_t *options);
runtime_sdk_bool_t runtime_cancel(const runtime_cancel_options_t *options);
void               runtime_free(const void *ptr);
```

## 事件订阅与触发

`onEvent` 通过控制位区分事件。含 `RUNTIME_CTRL_OPEN` 时登记或更新订阅，含 `RUNTIME_CTRL_END` 时退订或通知断连，其余为触发。应按位判断，带 `RUNTIME_CTRL_EXPECT_REPLY` 的帧还需要按收到的 `id` 和 `seq` 回复。

订阅以 `(clientId, eventId)` 为键。客户端触发或退订时，`flag = 0` 沿用当前订阅值，非零值只对本帧生效。没有对应订阅时保留来帧的 `flag`。触发不会改写订阅的过滤载荷。

## 调用顺序

任务、流和事件遵循同一组规则。

| 宿主调用 | 发送与完成 |
| --- | --- |
| `runtime_sync_*` | 立即发送并阻塞当前线程。允许经其他连接返回的同链同步反调。独立同步请求在业务执行前收到 `Busy` 错误回复。 |
| `runtime_async_*` | 正常调度时可并发发送。同步等待、业务处理器或完成回调内提交的独立请求先登记，恢复正常调度后发送。 |
| `runtime_task`、`runtime_stream`、`runtime_event` | 单向发送，不登记回复。 |

同步反调须携带当前栈顶的非零 CID，并在该层发出后、收到回复或取消前到达。SDK 自动传递 CID。即使属于同一条调用链，插件也只能回复或取消自己连接上的任务。

同步等待时按 `(clientId, id, seq)` 匹配异步回复并保存载荷。主线程恢复正常调度后按接收顺序执行完成回调和 `onReply`。回调可以发起同步调用，期间收到的其他完成不会递归进入当前回调。外部主循环须继续驱动 `runtime_poll()`。

宿主最多同时保留 64 层尚未返回的同步调用。再发起一层时按原接口返回失败，不发送该请求。已有调用可以正常回复并逐层返回。派发时间预算不限制同步调用的业务耗时。

共享内存回调内再次发起同步调用时，宿主处理一轮通知就会检查本次调用是否已完成。距上次活动约 500 µs 后，宿主启用唤醒通知，复查是否已有进展，再等待条件变量。通知可提前唤醒，2 ms 是兜底复查间隔。外层同步等待期间，业务代码仍占用当前调用栈。详见[嵌套等待与主线程响应](../BENCHMARK.zh-CN.md#嵌套等待与主线程响应)。

同步等待中，带 `ExpectReply` 的反向请求须在处理器返回前回复或取消，否则 Host 自动回传错误。若完成当前操作依赖 B，请同步调用 B。正常调度的入站请求仍可延迟回复。同一条流或订阅的同步帧和单向帧会先发出其依赖的排队前序帧。

提交失败时不保留回调。已受理的延期发送失败时，专属回调收到 `NULL`，没有专属回调时通知 `onCancel`。取消、断连会立即撤销等待和排队发送，专属回调在正常调度时收到 `NULL`。销毁时同步清理尚未交付的回调。流和事件可按 `seq` 取消单帧，`seq = 0` 取消该连接下同 ID 的全部帧。

断连时，该连接立即从 `runtime_list_clients` 中移除并禁止发送。等待中的同步调用按栈顺序返回。恢复正常调度后，宿主先派发已匹配的异步回复及未完成请求的失败回调，再对订阅逐个派发 `EVENT | END`，最后调用 `onClose`。上述回调中仍可通过 `runtime_client_info` 查询身份，`onClose` 返回后删除快照。外部主循环不要在同步回调内阻塞等待 `onClose`。

## 线程与动态库生命周期

- 在宿主 UI 线程初始化、派发和销毁运行时。Windows 的 `runtime_init` 依赖创建消息窗口的线程持续处理消息，macOS 依赖主线程的 CFRunLoop。注销事件源时会撤销未执行的唤醒。Linux 使用 `runtime_init_external`。
- 外部模式的 `onWakeup` 可能由后台线程调用，只通知所属线程执行 `runtime_poll`。不要在唤醒回调内销毁或卸载运行时。原生平台允许其他线程调用 `runtime_close_client`。
- 业务回调内可以请求 `runtime_destroy`，实际清理可能推迟到最外层返回。待所有调用、回调和已投递的工作退出后，在初始化线程执行 Loader 的 `close` 或 C# 的 `Dispose`。
- C/C++ 加载器通过动态库专用导出 `runtime_try_destroy` 确认销毁已完成。其他线程、同步等待或活动回调中调用 `close` 会保留库，`is_loaded` 仍为真。请在初始化线程退出回调后重试。请将新版加载器与同一批次的动态库一起部署。
- 在各自的 Node.js、Python 和 C# 绑定内，第一个初始化成功的包装实例负责结束会话。同一实例可以重复初始化，另一个实例的初始化会返回失败。未初始化的实例只能清理自己的监听和句柄。原生 C 与 C++ 接口仍直接操作进程级运行时。
- Python 建议使用 `with runtime_host_open(path) as host`，C# 使用 `using`。封装会保留原生回调引用，结束时请在所属线程显式调用 `close()` 或 `Dispose()`，避免依赖垃圾回收时机。

## SDK 目录与调试宿主

通过 `host.adapter(clientId)` 获取 C++、Python 或 Node 连接适配器。C# 使用 `host.Adapter(clientId)`。对端关闭后请丢弃该实例。保留原有按 ID 调用的接口。源码方式接入时，C# 还需编译 `common/dispatch/RuntimeEndpoint.cs`。安装后的 Python 模块依赖同目录中的 `_rapidlink_runtime.py`。

安装后保留 `include/` 与 `loader/` 的相对位置。直接链接时包含 `runtime-sdk.h` 或 `runtime-sdk.hpp`。动态加载时使用 `loader/c/runtime-sdk-c.h`，C++ 先包含 `loader/cpp/runtime-sdk-cpp.h`，再包含 `runtime-sdk.hpp`。Python 和 C# 封装分别位于 `python/` 和 `csharp/`，加载时传入动态库的绝对路径。

Windows 与 macOS 的 `bin/runtime-debug-host` 使用平台主循环，启动后打印进程、端口和协议版本。调试程序会回显要求回复的请求，传入 `--once` 可在首个客户端断开后正常销毁并退出。示例源码位于 `examples/debug-host/main.cpp`。

## 独立构建与测试

使用 CMake 3.21 或更新版本。Windows 预设使用 Visual Studio 2022。以下命令在 `host/` 目录运行。

```powershell
cmake --preset release-dll-x64
cmake --build --preset release-dll-x64 --parallel
ctest --preset release-dll-x64
cmake --install build/msvc-release-x64 --config Release --prefix build/sdk-x64
.\build\sdk-x64\bin\runtime-debug-host.exe --once
```

可替换为 `debug-dll-x64`、`release-dll-x86` 或 `debug-dll-x86`。静态库可在配置时追加 `-DRUNTIME_BUILD_STATIC=ON`。MSVC 默认 Release 使用 /MT，Debug 使用 /MTd，静态链接时调用方与依赖库需要使用相同的 CRT。用 `ctest --preset release-dll-x64 -N` 检查已注册的测试，Python 绑定测试需要匹配 DLL 架构的解释器，C# 测试需要 `csc.exe`，可通过 `-DRAPIDLINK_CSC=...` 指定。

以下命令在仓库根目录运行。

```sh
cmake -S host -B host/build -DCMAKE_BUILD_TYPE=Release -DRUNTIME_BUILD_NODE=ON
cmake --build host/build --parallel
ctest --test-dir host/build --output-on-failure
cmake --install host/build --prefix host/build/sdk
npm --prefix host/typescript install
npm --prefix host/typescript run test:pack
```

## WASM Host 验证

CI 使用 Emscripten 4.0.23 和 Node.js。激活 emsdk 后，在仓库根目录执行以下命令，链接最终的 JS 与 WASM 产物，分别使用 `SharedArrayBuffer` 和普通 `ArrayBuffer` 检查宿主初始化、元数据回调和槽位回收。

```sh
emcmake cmake -S host -B build/wasm -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build/wasm --target runtime-wasm-test --parallel
ctest --test-dir build/wasm --output-on-failure --no-tests=error
```

Worker 使用外部派发模式时，通过 `runtime_init_external` 初始化，再调用 `runtime_poll` 处理就绪工作。
