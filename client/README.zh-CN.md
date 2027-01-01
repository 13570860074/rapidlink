[English](./README.md) | 简体中文

# RapidLink Client (`client/`)

`client/` 提供独立原生 Client 和 TypeScript SDK。两者复用 WebSocket 握手、共享内存传输和宿主发现逻辑。浏览器入口使用纯 TypeScript。

## ABI v1 使用约定

加载器启动时校验 ABI v1、Envelope v1 和本端必需的导出。任务、流和事件的异步接口直接接收回调函数指针。传入 `NULL` 时，普通回复由 `onReply` 处理。

同步调用失败时，结果指针、计数和回复字段会清空。`data`、`capacity` 仍归调用方，复用前要释放上次返回的独立结果。Python 与 C# 的版本查询在关闭后仍返回加载时的值。需要记录回调异常时，可设置 Python 的 `on_callback_error` 或 C# 的 `CallbackError`。报告函数在原回调线程执行，唤醒回调可能来自后台线程。

## 原生接入

从仓库根目录执行以下命令即可生成独立 SDK。该目标不需要 Node.js 或 libuv。

```bash
cmake -S client -B build/client-sdk -DCMAKE_BUILD_TYPE=Release
cmake --build build/client-sdk --config Release --parallel
cmake --install build/client-sdk --config Release --prefix ./dist/client-sdk
```

| 语言 | 安装目录中的入口 | 按连接发起同步请求 |
| --- | --- | --- |
| C | `include/client-sdk.h` 或 `loader/c/client-sdk-c.h` | `rl_client_sync_task(&options, &out)` |
| C++ | `include/client-sdk.hpp`，动态加载时先包含 `loader/cpp/client-sdk-cpp.h` | `client.adapter(id).taskSync(options, out)` |
| Python | `python/rapidlink_client.py` 和 `python/_rapidlink_runtime.py` | `peer.task_sync(flag, data, buffer)` |
| C# | `csharp/RapidLinkClient.cs` 和 `csharp/RuntimeEndpoint.cs` | `peer.TaskSync(flag, data, buffer, out ctrl)` |

原生 Client 每个动态库实例使用一个所属线程。通过 `rl_client_init_external` 注册唤醒函数。这个函数可能在后台线程运行，只应通知所属线程执行 `rl_client_poll()`。也可以传空回调，在自己的主循环里主动轮询。握手、收发、回调和退出都在所属线程完成。同步调用期间对端需要有独立的执行线程或进程驱动其主循环。

1. 用 `rl_client_list_hosts` 枚举本机宿主，或直接提供已知端口。用 `rl_client_connect` 发起连接。返回真代表接受请求，握手结束时回调一次。失败或销毁时 ID 为零。
2. 通过 `rl_client_on` 注册监听。按回调中的连接 ID 选择适配器。回包沿用消息的 `id` 和 `seq`。同步重入时必须当场回复或取消。等待结束后才派发延迟的异步回调。
3. `rl_client_sync_task` 的 `out` 先清零，需要复用时再填写 `data` 和 `capacity`。传 `NULL` 作为整个输出参数只等待完成。同步流和事件的独立回复、宿主信息快照由 `rl_client_free` 释放。回调参数仅在回调内有效。
4. `rl_client_close` 关闭一条连接。`rl_client_destroy` 终止整个会话。C++ 适配器只保存本地连接 ID，断连或重启后必须重新获取。动态加载器应在最外层调用和回调返回后卸载。

### 同步任务的回复缓冲区

每次只发送一次请求。缓冲区足够时，非空载荷写入原缓冲区。未提供缓冲区或容量不足时，运行时返回完整的独立回复，原缓冲区不变。嵌套反调为每层准备独立的输出区。

```c
uint8_t storage[1024];
runtime_reply_buffer_t out = {0};
out.data = storage;              /* 可省略这两行，使用独立回复 */
out.capacity = sizeof(storage);
if (rl_client_sync_task(&options, &out)) {
    /* 读取 out.reply.ctrl、out.reply.payload 和 out.reply.payloadLen */
    if (out.overflow) rl_client_free(out.overflow);
}
```

- C 和 C++ 读取 `out.reply` 后，仅释放非空的 `out.overflow`。调用方保留 `data` 的所有权。C++ 直接调用 `peer.taskSync(options)` 得到的非空指针由 `peer.free` 释放。
- Python 的 `peer.task_sync(flag, data)` 返回的 `Envelope.payload` 为 `bytes`，提供 `buffer` 时为有效区间的 `memoryview`。需要长期持有时先复制。
- C# 的 `peer.TaskSync(flag, data)` 返回 `RuntimeEnvelope`。指定数组的重载 `peer.TaskSync(flag, data, buffer, out ctrl)` 返回 `ArraySegment<byte>?`。仅使用其有效区间，可保留 `Array` 用于下次调用。

Python 示例假定 `library_path` 指向 Client 动态库，`port` 指向已启动的回显宿主。

```python
from threading import Event
from rapidlink_client import RuntimeClient, EnvelopeCtrl

ready = Event()
with RuntimeClient(library_path) as client:
    opened = []
    if not client.init_external(ready.set) or not client.connect(port, opened.append):
        raise RuntimeError("Client startup failed")
    while not opened:
        ready.wait()
        ready.clear()
        while client.poll():
            pass
    peer = opened[0]
    if peer is None:
        raise ConnectionError("Handshake failed")
    result = peer.task_sync(1, b"hello", bytearray(64))
    if result is not None:
        if result.ctrl & EnvelopeCtrl.ERROR:
            raise RuntimeError(bytes(result.payload))
        print(bytes(result.payload))
```

完整的双端示例见 [C++](tests/native-test.cpp)、[Python](tests/test_client.py) 和 [C#](tests/ClientBinding.cs)。从源码接入 C# 时，公共文件在 `common/dispatch/RuntimeEndpoint.cs`。

## TypeScript 接入

Node.js 由 `src/node-binding/` 接入 libuv，与独立原生 SDK 共用连接层和 C++ 同步等待栈。TypeScript 保留跨通道的异步调度和原始帧接口，便于同一应用混用原生、浏览器和 WASM 通道。

插件通过 `RuntimeClient` 发现宿主并注册自己创建的 [RuntimeAdapter](typescript/README.zh-CN.md#按连接使用-runtimeadapter)，每个实例只处理一条连接上的[业务调用](typescript/README.zh-CN.md#业务调用)。TypeScript 编解码器由 npm 安装，原生扩展使用仓库的 C++ 编解码器。两者均采用 [Envelope v1](../envelope/README.zh-CN.md) 的 48 字节定长包头。按 ID 收发的 `ChannelClient`、原生绑定、控制协议和内部管理器位于 `@rapidlink/client/advanced`。详见 [SDK 入口](typescript/README.zh-CN.md#sdk-入口)。

## 宿主发现与传输机制

1. **多环境零副作用宿主发现（`runHostApps` / `runHostAppsAsync`）**：
   - **Node.js / 原生进程**通过 [共用的注册表读取模块](../common/host-registry/host-registry-reader.h) 扫描本机宿主注册文件，校验文件锁并清理崩溃进程的残留文件，无需探测网络端口。
   - **浏览器 Web 前端**先向端口 `12500` 请求 `GET /.rapidlink/v1/hosts`。如果请求失败、响应无效或列表为空，再并发请求 `12501..12529`，选取首个有效的非空列表。发现过程仅使用 HTTP。
     返回的宿主表可以包含 `12530` 及以上端口。若所有入口都不可用，浏览器无法自动发现更高端口的宿主，已知端口时可用 `client.registerAdapterAsync(port, adapter)` 直连。
   - **WASM 同页虚拟宿主**通过 `registerLocalHost` 注册。省略 `hostPort` 时从 `100001` 自动分配。手动指定的 `hostPort` 和 Hub 的 `virtualPort` 必须是 `65536..2147483647` 的整数，传入 `0` 或其他无效值会抛出 `RangeError`。
2. **透明 Fast Track 共享内存加速与浏览器同步回退**：
   - 原生客户端在 WebSocket 完成标准 JSON 控制握手后，自动通过 `CreateFastChannelTask`（`0xFFFF0005`）协商升级至每连接独占共享内存通道（单分片 `1 MiB`，最大重组 `64 MiB`），支持 `sendAsync` 异步请求与 `sendRequestSync` 同步借用回复视图；升级超时时回退至 WebSocket，纯浏览器环境则通过 WebSocket 承载异步消息并配合同端口 `POST /.rapidlink/v1/wheel` 长轮询支持 `sendSync` 同步及嵌套重入调用。
   - 升级成功后，共享内存收发故障会关闭对应连接，等待中的请求按断连规则结算。重新连接后，由业务判断是否重新提交命令。
   - WebSocket 主线程批次尚未转交完时，新消息继续入队。同槽合并的多帧在同步反调重入时也保持接收顺序。
   - `CreateFastChannel` 请求载荷为 `{}`。回复槽状态为 2 时，客户端读完后原子清零并通过原有请求信号量或事件唤醒宿主。普通回复无需额外通知。

## 事件订阅

每条连接按 `flag` 和过滤参数的字节内容复用宿主订阅。第一次登记发送 Open，最后一次退订发送 End。过滤条件只在登记时比较，后续事件按远端 ID 分发。不同连接、不同标志或不同过滤字节各自独立。

| Client 适配器 | 登记并取得本地句柄 | 移除一次 | 移除本连接上同一回调的全部登记 |
|---|---|---|---|
| TypeScript | `const h = peer.subscribe(42, filter, fn)` | `peer.unsubscribe(h)` | `peer.unsubscribe(fn)` |
| Python | `h = peer.subscribe(42, data, fn)` | `peer.unsubscribe(h)` | `peer.unsubscribe(fn)` |
| C# | `ulong h = peer.Subscribe(42, data, fn)` | `peer.Unsubscribe(h)` | `peer.Unsubscribe(fn)` |
| C++ | `uint64_t h = peer.subscribe(options, fn, user)` | `peer.unsubscribe(h)` | `peer.unsubscribe(fn)` |

TypeScript、Python 和 C# 可省略过滤参数，回调接收一条业务消息。回调按登记顺序执行，要求回执时采用最后一个返回的字节数组，没有结果时回复空字节。C# 可传入 `Action<RuntimeEnvelope>` 或 `Func<RuntimeEnvelope, byte[]>`。C++ 使用 `runtime_event_callback_t`，回调内可用 `reply` 回复，未回复时自动回空字节。回调内退订不会中断本轮快照，C++ 的 `user` 需在本轮派发结束前保持有效。

带回调时返回的句柄仅用于退订。需要主动触发事件时，可从消息的 `id` 取得远端 ID，或使用不带回调的原始订阅。原始调用和 C 的 `rl_client_subscribe` 返回共享的远端 ID，每次成功登记都要配对一次退订。收到远端 End 或连接关闭时自动清理。登记失败返回 0，退订失败返回假。

## 调用与回调

Host 负责安排跨插件调用的顺序。Client 在同步等待时继续处理反向调用、单向通知、回复匹配与取消。独立的异步请求和完成回调由任务层排队，当前 JS 调用栈退出后再处理。单向 `send` 直接发送。对同一条流或订阅，后续单向帧和同步帧会先发出排队的前序帧。

`taskAsync` 的 `onTaskId` 可用于获取取消所需的 ID。打开流后，数据帧和结束帧都需要 `taskId`。事件触发和退订时，宿主按连接和 `eventId` 查找订阅，省略 `flag` 或传入 `0` 时沿用订阅值。通用等待入口只接受请求、流和事件，回复和取消请使用 `reply`、`replyError` 和 `cancel`。

同步等待没有业务总超时。等待期间收到带 `ExpectReply` 的反向调用时，处理器需要在本次回调中回复。缺少监听器、处理器抛错或同步重入期间未及时回复时，Client 会发送错误回复。

同一 JS 线程最多同时保留 64 层尚未返回的同步调用。超过上限时，`sendSync` 和 `sendRequestSync` 在发出新请求前返回 `null`。已有调用仍可正常回复，退栈后可继续发起同步调用。

[嵌套调用与 CPU 实测](../BENCHMARK.zh-CN.md#嵌套调用与-cpu)覆盖插件 `sendRequestSync` 发起请求、宿主同步反调、插件再次同步查询宿主并逐层返回的完整路径。表中 Client CPU 包括 Node.js 进程的全部线程。

当同一条流存在多个等待时，`Cancel(id, seq)` 的非零序号只取消对应帧。序号为零会取消当前连接下该 ID 的全部同步与异步等待。传输层处理完同步栈后仍会把整流取消交给任务层。命中出站等待的取消不会重复触发 `RuntimeAdapter.onCancel`。

正常断连和 `adapter.close()` 会停止该连接的收发。同步等待期间的关闭通知会延期。已匹配回复保留原结果，未完成的专属回调收到 `null`，最后派发 `onClose`。显式 `destroy()` 会同步清理所有连接和排队工作，尚未派发的专属回调与 `sendAsync` 请求一律以 `null` 结算一次。

## 同一个 RuntimeClient 连接多个宿主

同版本宿主可以有相同的 `hostType`。发现时用 `processId` 和 `hostPort` 区分实例，建连后用各自的适配器保存文档和会话状态。`client.adapters()` 列出在线实例，`client.findAdapter(clientId)` 可按连接 ID 找到原对象。进程重启后即使复用了端口，也要注册新实例。跨调用保留 `sendRequestSync()` 的结果时立即用 `?.slice()` 复制，下一次查询其他宿主也可能覆盖原来的借用视图。

可以并行调用 `registerAdapterAsync`，为每个宿主传入不同的适配器实例。原生层按连接确认协议版本已经登记、该连接已有的通道状态通知已经派发，再交给 JS。可以在 `onBeforeExpose` 中或建连成功后立即发送初始化请求。回退到 WebSocket 的连接也能完成初始化，此时 `isFastChannel()` 返回 `false`。

Client 同步等待 A 时，B 独立发来的 `taskSync` 会在进入 JS 监听器之前收到 `Busy` 错误回复。同链的同步反调可以进入，处理器应当场回复。SDK 自动维护调用链，业务代码无需填写标识。独立的 `taskAsync` 会等当前 JS 调用栈退出后再派发。

构建两端后，从仓库根目录运行 `node client/typescript/test/multi-host.stress.mjs 120 1000`。脚本用四个独立的原生 Host 进程模拟两个 acad2024、一个 acad2026 和一个 revit。`crossPlugin` 用例再接入第二个插件进程，验证同链跨连接反调、`await` 后独立调用被拒绝和后续调用恢复。第一个参数是每组重叠轮数，每 12 轮覆盖所有有序宿主对。第二个参数是额外的四宿主建连轮数，省略时跳过建连压力测试。

在 macOS ARM64 上，4,000 次并行建连中首个 `sendAsync` 返回 `null` 的次数从 [修复前的 8 次](../docs/benchmarks/2026-12-30-multi-host.json) 降至 [修复后的 0 次](../docs/benchmarks/2026-12-30-multi-host-bind-fix.json)。脚本会检查 `firstCalls`，首次请求失败即使重试成功也会导致测试失败。脚本分别统计同步等待中进入监听器的次数 `waitingAtEntry` 和业务执行前拒绝的次数 `busy`。

## 原生模块

Client 与 Host 共用 ABI v1，通信使用 Envelope v1。加载器校验 `abiVersion()`、`envelopeVersion()` 和必需方法。当前平台缺少预构建文件时，`RuntimeClient` 可以回退到 HTTP 发现和 WebSocket。文件存在但加载失败或版本不匹配时，`init()` 会抛出错误。

同一个原生模块只能绑定一个 Node.js 环境的 libuv 事件循环。这个环境中的多个 `RuntimeClient` 可以共享模块。另一个 Worker 同时加载会得到 `ERR_RAPIDLINK_NATIVE_IN_USE`。销毁单个 Runtime 不会转移所有权，所属环境退出后其他 Worker 才能接管。仅使用浏览器入口和 WASM SAB 的 Worker 不受此限制。

## 构建与测试

从仓库根目录执行。端到端测试需要使用同一版本源码构建的 Host 和 Client 原生扩展。

```sh
cmake -S . -B build/client-tests -DCMAKE_BUILD_TYPE=Release -DRAPIDLINK_BUILD_CLIENT_NODE=ON -DRAPIDLINK_BUILD_HOST_NODE=ON
cmake --build build/client-tests --config Release --target node_native runtime_node --parallel
npm --prefix host/typescript install
npm --prefix host/typescript run build
(cd client/typescript && npm ci)
npm --prefix client/typescript run test:integration
npm --prefix client/typescript run test:pack
```

Windows 使用 VS 2022 和匹配目标架构的 Node 头文件、导入库。可通过 `NODE_HEADER_ROOT` 指定包含 `include/node/node_api.h` 与 `x64/node.lib` 或 `ia32/node.lib` 的 node-gyp 缓存目录。MSVC 默认与 Envelope 共用 `/MT` 或 `/MTd`，并通过 `delayimp` 从当前宿主加载 Node 导出，支持改名后的 Electron 可执行文件。

在 Windows 上构建时，按目标架构选择 `npm --prefix client/typescript run native:win:x64`、`native:win:x86` 或 `native:win:arm64`。测试进程加载的扩展必须与其架构一致。发布前还应在实际 Electron 应用中验证原生加载、连接、同步回调和关闭。
