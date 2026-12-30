# RapidLink Host (`host/`)

`host/` 是 RapidLink 的跨语言原生与 WASM 宿主运行时服务端（C ABI v2），与同级 `common/`、`envelope/`、`client/`、`3rdparty/` 自包含构建，零外部仓库与零 `rapidbuf` 依赖，在 C、C++、TypeScript、C#、Python 五种宿主语言上提供严格统一的 `RuntimeHost` 面向对象接口：

- `include/`：宿主公开头文件，包含纯 C ABI 契约头 `include/runtime-sdk.h`（动态库导出 29 个纯 C 函数，零 STL 跨编译器耦合）与 C++ 面向对象封装头 `include/runtime-sdk.hpp`（静态链接与 `runtime-sdk-cpp.h` 动态加载双模式通用）；
- `src/`：核心实现（同端口 WebSocket + HTTP 服务端、`FHostManager` 本地文件句柄锁宿主表与宿主发现服务、每连接独占 Fast Track 共享内存通道、任务/流/事件调度，`src/node-binding/` 隔离 `runtime_node` N-API 绑定）；
- `loader/`：`c/` 与 `cpp/` 动态加载器，面向旧版工具链按需加载动态库；
- `csharp/`、`python/`、`typescript/`：平级多语言宿主绑定（`RuntimeHost` in `RuntimeSdk.cs`、`RuntimeHost` in `runtime_sdk.py`、`@rapidlink/host` 及 `./wasm` Worker 宿主引导器）；
- `tests/`：C99/C++98 头文件跨位数布局检查、C/C++ 动态加载器、Python `ctypes` 与 C# 端到端集成测试（TypeScript N-API 测试位于 `typescript/test/`）。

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

## 公开 C API 接口（共 29 个导出符号）

```c
uint32_t           runtime_abi_version(void);
uint32_t           runtime_envelope_version(void);
runtime_sdk_bool_t runtime_init(const runtime_init_options_t *options);
runtime_sdk_bool_t runtime_init_external(const runtime_init_options_t *options, runtime_wakeup_callback_t onWakeup, void *userData);
void               runtime_destroy(void);
runtime_sdk_bool_t runtime_poll(void);
runtime_sdk_bool_t runtime_is_in_sync_wait(void);
runtime_sdk_bool_t runtime_host_info(runtime_host_info_t **outInfo);
runtime_sdk_bool_t runtime_list_hosts(runtime_host_info_t **outHosts, uint32_t *outCount);
runtime_sdk_bool_t runtime_client_info(uint32_t clientId, runtime_client_info_t **outInfo);
runtime_sdk_bool_t runtime_list_clients(runtime_client_info_t **outClients, uint32_t *outCount);
runtime_sdk_bool_t runtime_close_client(uint32_t clientId);

uint32_t           runtime_on(const runtime_callbacks_t *callbacks);
runtime_sdk_bool_t runtime_off(uint32_t listenerId);

uint64_t           runtime_task(const runtime_task_options_t *options);
uint64_t           runtime_async_task(const runtime_task_options_t *options, const runtime_task_callback_t *callback, void *userData);
runtime_sdk_bool_t runtime_sync_task(const runtime_task_options_t *options, runtime_envelope_t **outReply);

uint64_t           runtime_stream(const runtime_stream_options_t *options);
runtime_sdk_bool_t runtime_async_stream(const runtime_stream_options_t *options, const runtime_stream_callback_t *callback, void *userData);
runtime_sdk_bool_t runtime_sync_stream(const runtime_stream_options_t *options, runtime_envelope_t **outReply);

uint32_t           runtime_event_count(uint32_t flag);
runtime_sdk_bool_t runtime_event_envelopes(uint32_t flag, runtime_event_item_t **outItems, uint32_t *outCount);
runtime_sdk_bool_t runtime_event(const runtime_event_options_t *options);
runtime_sdk_bool_t runtime_async_event(const runtime_event_options_t *options, const runtime_event_callback_t *callback, void *userData);
runtime_sdk_bool_t runtime_sync_event(const runtime_event_options_t *options, runtime_envelope_t **outReply);

runtime_sdk_bool_t runtime_reply(const runtime_reply_options_t *options);
runtime_sdk_bool_t runtime_reply_error(const runtime_reply_options_t *options);
runtime_sdk_bool_t runtime_cancel(const runtime_cancel_options_t *options);
void               runtime_free(const void *ptr);
```

## 调用顺序

任务、流和事件遵循同一组规则。

| 宿主调用 | 发送与完成 |
| --- | --- |
| `runtime_sync_*` | 立即发送并阻塞当前线程。只允许当前同步层的连接反向发起新业务，嵌套调用由内向外返回。 |
| `runtime_async_*` | 正常调度时可并发发送。同步等待、业务处理器或完成回调内提交的独立请求先登记，恢复正常调度后发送。 |
| `runtime_task`、`runtime_stream`、`runtime_event` | 单向发送，不登记回复。 |

同步等待时按 `(clientId, id, seq)` 匹配异步回复并保存载荷。主线程恢复正常调度后按接收顺序执行完成回调和 `onReply`。回调可以发起同步调用，期间收到的其他完成不会递归进入当前回调。外部主循环须继续驱动 `runtime_poll()`。

宿主最多同时保留 64 层尚未返回的同步调用。再发起一层时按原接口返回失败，不发送该请求。已有调用可以正常回复并逐层返回。派发时间预算不限制同步调用的业务耗时。

共享内存回调内再次发起同步调用时，宿主处理一轮通知就会检查本次调用是否已完成。距上次活动约 500 µs 后，宿主启用唤醒通知，复查是否已有进展，再等待条件变量。通知可提前唤醒，2 ms 是兜底复查间隔。外层同步等待期间，业务代码仍占用当前调用栈。详见[嵌套等待与主线程响应](../BENCHMARK.md#嵌套等待与主线程响应)。

同步等待中，带 `ExpectReply` 的反向请求须在处理器返回前回复或取消，否则 Host 自动回传错误。若完成当前操作依赖 B，请同步调用 B。正常调度的入站请求仍可延迟回复。同一条流或订阅的同步帧和单向帧会先发出其依赖的排队前序帧。

提交失败时不保留回调。已受理的延期发送失败时，专属回调收到 `NULL`，没有专属回调时通知 `onCancel`。取消、断连会立即撤销等待和排队发送，专属回调在正常调度时收到 `NULL`。销毁时同步清理尚未交付的回调。流和事件可按 `seq` 取消单帧，`seq = 0` 取消该连接下同 ID 的全部帧。

断连时，该连接立即从 `runtime_list_clients` 中移除并禁止发送。等待中的同步调用按栈顺序返回。恢复正常调度后，宿主先派发已匹配的异步回复及未完成请求的失败回调，再对订阅逐个派发 `EVENT | END`，最后调用 `onClose`。上述回调中仍可通过 `runtime_client_info` 查询身份，`onClose` 返回后删除快照。外部主循环不要在同步回调内阻塞等待 `onClose`。

## 线程与动态库生命周期

- 在宿主 UI 线程初始化、派发和销毁运行时。Windows 的 `runtime_init` 依赖创建消息窗口的线程持续处理消息，macOS 依赖主队列。Linux 使用 `runtime_init_external`。
- 外部模式的 `onWakeup` 可能由后台线程调用，只通知所属线程执行 `runtime_poll`。不要在唤醒回调内销毁或卸载运行时。原生平台允许其他线程调用 `runtime_close_client`。
- 业务回调内可以请求 `runtime_destroy`，实际清理可能推迟到最外层返回。待所有调用、回调和已投递的工作退出后，在初始化线程执行 Loader 的 `close` 或 C# 的 `Dispose`。
- C/C++ Loader 在同步等待期间拒绝卸载，此时 `is_loaded` 仍为真。普通回调是否已经返回由宿主保证。Python 和 C# 的封装还会拒绝在自身业务回调内关闭库，以及在其他线程销毁或关闭已初始化的实例。

## SDK 目录与调试宿主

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
