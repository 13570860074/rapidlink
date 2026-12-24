# RapidLink Host (`host/`)

`host/` 是 RapidLink 的跨语言原生与 WASM 宿主运行时服务端（v1.0.0 ABI），与同级 `envelope/`、`client/`、`3rdparty/` 自包含构建，零外部仓库与零 `rapidbuf` 依赖，在 C、C++、TypeScript、C#、Python 五种宿主语言上提供严格统一的 `RuntimeHost` 面向对象接口：

- `include/`：宿主公开头文件，包含纯 C ABI 契约头 `include/runtime-sdk.h`（动态库导出 31 个纯 C 函数，零 STL 跨编译器耦合）与 C++ 面向对象封装头 `include/runtime-sdk.hpp`（静态链接与 `runtime-sdk-cpp.h` 动态加载双模式通用）；
- `src/`：核心实现（`12500..12529` 循环探测同端口 WebSocket + HTTP 服务端、`FRuntimeHostService` 本地文件句柄锁宿主表与宿主发现服务、每连接独占 64MB Fast Track 共享内存通道、任务/流/事件调度，`src/node-binding/` 隔离 `runtime_node` N-API 绑定）；
- `loader/`：`c/` 与 `cpp/` 动态加载器，面向旧版工具链按需加载动态库；
- `csharp/`、`python/`、`typescript/`：平级多语言宿主绑定（`RuntimeHost` in `RuntimeSdk.cs`、`RuntimeHost` in `runtime_sdk.py`、`@opencax/runtime-host` 及 `./wasm` Worker 宿主引导器）；
- `tests/`：C99/C++98 头文件跨位数布局检查、动态加载器、Python ctypes 与 TypeScript N-API 端到端集成测试。

## 核心发现与控制协议设计

1. **循环端口探测（`12500..12529`）+ 每条 WebSocket 同端口承载 HTTP + 本地文件锁宿主表**：
   - 每个原生宿主启动时在 `12500..12529` 端口段循环判断端口是否已开启，绑定首个未开启端口并同时承载该宿主的 WebSocket 与 HTTP 服务；
   - `FWebSocketServer` 仅通过 `onHttpMsg` 抛出纯传输层 `FHttpRequest` -> `FHostConnectService::handleHttpMsg` -> `FEventManager`（`kConnect_HttpMsg`），零业务耦合；
   - `FRuntimeHostService` 在 `<temp>/rapidlink/<domain>/hosts/<pid>-<port>.json` 写入标准 JSON 记录并持有 OS 文件句柄存活锁（POSIX `flock` / Windows `LockFileEx`），支持多租户 `domain` 隔离、最大 `256 KB` 动态自定义元数据 `setHostData` 以及宿主间相互发现 `listHosts`；
   - `FRuntimeHostService` 仅匹配并响应 `GET /.rapidlink/v1/hosts` 与 `/.rapidlink/v1/info`（附带 `Access-Control-Allow-Private-Network: true`），其余 HTTP 路由保持开放供其他业务服务扩展；
   - WASM Worker 宿主通过 `globalThis.__rapidlinkOnHostMeta` 将 `domain` 与 `hostData` 实时同步到主线程虚拟宿主注册表（虚拟端口 `100001+`）。
2. **零 `rapidbuf` 核心任务类（`src/task-manager/core/`）**：
   - 内部握手、宿主信息查询与共享内存通道升级按“一个任务一个类”声明在 `src/task-manager/task.h` 与 `src/task-manager/core/` 下（`FInitHostTask`、`FInitClientTask`、`FQueryHostInfoTask`、`FCreateFastChannelTask`、`FCloseFastChannelTask`），载荷统一使用标准 UTF-8 JSON，控制 `flag` 固定占用 `0xFFFF0001..0xFFFF0006`，业务层低段位 `flag`（`0..0xFFFEFFFF`）完全零占用。

## 公开 C API 接口（共 31 个导出符号）

```c
uint32_t           runtime_abi_version(void);
uint32_t           runtime_envelope_version(void);
runtime_sdk_bool_t runtime_init(void);
runtime_sdk_bool_t runtime_init_ex(const runtime_init_options_t *options);
void               runtime_destroy(void);
runtime_sdk_bool_t runtime_poll(void);
runtime_sdk_bool_t runtime_run(void);
void               runtime_stop(void);
runtime_sdk_bool_t runtime_is_in_sync_wait(void);
runtime_sdk_bool_t runtime_set_host_type(const char *hostType);
runtime_sdk_bool_t runtime_set_domain(const char *domain);
runtime_sdk_bool_t runtime_set_host_data(const uint8_t *data, uint32_t len);
int32_t            runtime_get_bound_port(void);
runtime_sdk_bool_t runtime_list_hosts(runtime_host_info_t **outHosts, uint32_t *outCount);

uint32_t           runtime_on(const runtime_callbacks_t *callbacks);
runtime_sdk_bool_t runtime_off(uint32_t listenerId);
uint64_t           runtime_next_task_id(void);

uint64_t           runtime_task(const runtime_task_options_t *options);
runtime_sdk_bool_t runtime_async_task(const runtime_task_options_t *options, const runtime_task_callback_t *callback, void *userData);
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
runtime_sdk_bool_t runtime_cancel(const runtime_cancel_options_t *options);
void               runtime_free(const void *ptr);
```

## 独立构建与测试

```sh
cmake -S host -B host/build -DCMAKE_BUILD_TYPE=Release -DRUNTIME_BUILD_NODE=ON
cmake --build host/build --parallel
ctest --test-dir host/build --output-on-failure
npm --prefix host/typescript test
```
