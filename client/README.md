# RapidLink Client (`client/`)

`client/` 是 RapidLink 的跨平台客户端通信运行时模块，与同级 `common/`、`envelope/`、`host/`、`3rdparty/` 完全自包含协同构建，零外部仓库与零 `rapidbuf` 依赖：

- `src/`：服务于 `@rapidlink/client` 的 C++17 原生客户端加速内核（`HostManager` 本地文件锁宿主表零探测读取、WebSocket 客户端、`protocol/core/` 标准 JSON 控制任务握手、每连接独占 Fast Track 共享内存加速通道、`sendSync` 主线程嵌套同步等待），其中 N-API 接口封装位于 `src/node-binding/`，跨线程主循环调度基于 Node.js `libuv`；
- `typescript/`：TypeScript 客户端包（`@rapidlink/client`），通过 `"import"`（Node.js / Electron 原生加载器入口）与 `"browser"`（纯浏览器宿主同端口 HTTP 发现 + WebSocket / HTTP 同步长轮询 + WASM `SharedArrayBuffer` 入口）条件导出统一跨端 API。

插件通过 `RuntimeClient` 发现宿主并注册自己创建的 [RuntimeAdapter](typescript/README.md#按连接使用-runtimeadapter)，每个实例只处理一条连接上的[业务调用](typescript/README.md#业务调用)。TypeScript 编解码器由 npm 安装，原生扩展使用仓库的 C++ 编解码器。两者均采用 [Envelope v1](../envelope/README.md) 的 48 字节定长包头。按 ID 收发的 `ChannelClient`、原生绑定、控制协议和内部管理器位于 `@rapidlink/client/advanced`。详见 [SDK 入口](typescript/README.md#sdk-入口)。

## 宿主发现与传输机制

1. **多环境零副作用宿主发现（`runHostApps` / `runHostAppsAsync`）**：
   - **Node.js / 原生进程**通过 [共用的注册表读取模块](../common/host-registry/host-registry-reader.h) 扫描本机宿主注册文件，校验文件锁并清理崩溃进程的残留文件，无需探测网络端口。
   - **浏览器 Web 前端**先向端口 `12500` 请求 `GET /.rapidlink/v1/hosts`。如果请求失败、响应无效或列表为空，再并发请求 `12501..12529`，选取首个有效的非空列表。发现过程仅使用 HTTP。
     返回的宿主表可以包含 `12530` 及以上端口。若所有入口都不可用，浏览器无法自动发现更高端口的宿主，已知端口时可用 `client.registerAdapterAsync(port, adapter)` 直连。
   - **WASM 同页虚拟宿主**通过 `registerLocalHost` 注册。省略 `hostPort` 时从 `100001` 自动分配。手动指定的 `hostPort` 和 Hub 的 `virtualPort` 必须是 `65536..2147483647` 的整数，传入 `0` 或其他无效值会抛出 `RangeError`。
2. **透明 Fast Track 共享内存加速与浏览器同步回退**：
   - 原生客户端在 WebSocket 完成标准 JSON 控制握手后，自动通过 `CreateFastChannelTask`（`0xFFFF0005`）协商升级至每连接独占共享内存通道（单分片 `1 MiB`，最大重组 `64 MiB`），支持 `sendAsync` 异步请求与 `sendRequestSync` 零拷贝同步调用；升级超时时回退至 WebSocket，纯浏览器环境则通过 WebSocket 承载异步消息并配合同端口 `POST /.rapidlink/v1/wheel` 长轮询支持 `sendSync` 同步及嵌套重入调用。
   - 升级成功后，共享内存收发故障会关闭对应连接，等待中的请求按断连规则结算。重新连接后，由业务判断是否重新提交命令。
   - WebSocket 主线程批次尚未转交完时，新消息继续入队。同槽合并的多帧在同步反调重入时也保持接收顺序。
   - `CreateFastChannel` 请求载荷为 `{}`。回复槽状态为 2 时，客户端读完后原子清零并通过原有请求信号量或事件唤醒宿主。普通回复无需额外通知。

## 调用与回调

Host 负责安排跨插件调用的顺序。Client 在同步等待时继续处理反向调用、单向通知、回复匹配与取消。独立的异步请求和完成回调由任务层排队，当前 JS 调用栈退出后再处理。单向 `send` 直接发送。对同一条流或订阅，后续单向帧和同步帧会先发出排队的前序帧。

`taskAsync` 的 `onTaskId` 可用于获取取消所需的 ID。打开流后，数据帧和结束帧都需要 `taskId`。事件触发和退订时，宿主按连接和 `eventId` 查找订阅，省略 `flag` 或传入 `0` 时沿用订阅值。通用等待入口只接受请求、流和事件，回复和取消请使用 `reply`、`replyError` 和 `cancel`。

同步等待没有业务总超时。等待期间收到带 `ExpectReply` 的反向调用时，处理器需要在本次回调中回复。缺少监听器、处理器抛错或同步重入期间未及时回复时，Client 会发送错误回复。

同一 JS 线程最多同时保留 64 层尚未返回的同步调用。超过上限时，`sendSync` 和 `sendRequestSync` 在发出新请求前返回 `null`。已有调用仍可正常回复，退栈后可继续发起同步调用。

[嵌套调用与 CPU 实测](../BENCHMARK.md#嵌套调用与-cpu)覆盖插件 `sendRequestSync` 发起请求、宿主同步反调、插件再次同步查询宿主并逐层返回的完整路径。表中 Client CPU 包括 Node.js 进程的全部线程。

当同一条流存在多个等待时，`Cancel(id, seq)` 的非零序号只取消对应帧。序号为零会取消当前连接下该 ID 的全部同步与异步等待。传输层处理完同步栈后仍会把整流取消交给任务层。命中出站等待的取消不会重复触发 `RuntimeAdapter.onCancel`。

正常断连和 `adapter.close()` 会停止该连接的收发。同步等待期间的关闭通知会延期。已匹配回复保留原结果，未完成的专属回调收到 `null`，最后派发 `onClose`。显式 `destroy()` 会同步清理所有连接和排队工作，尚未派发的专属回调与 `sendAsync` 请求一律以 `null` 结算一次。

## 同一个 RuntimeClient 连接多个宿主

同版本宿主可以有相同的 `hostType`。发现时用 `processId` 和 `hostPort` 区分实例，建连后用各自的适配器保存文档和会话状态。`client.adapters()` 列出在线实例，`client.findAdapter(clientId)` 可按连接 ID 找到原对象。进程重启后即使复用了端口，也要注册新实例。跨调用保留 `sendRequestSync()` 的结果时立即用 `?.slice()` 复制，下一次查询其他宿主也可能覆盖原来的借用视图。

可以并行调用 `registerAdapterAsync`，为每个宿主传入不同的适配器实例。原生层按连接确认协议版本已经登记、该连接已有的通道状态通知已经派发，再交给 JS。可以在 `onBeforeExpose` 中或建连成功后立即发送初始化请求。回退到 WebSocket 的连接也能完成初始化，此时 `isFastChannel()` 返回 `false`。

Client 同步等待 A 时，B 独立发来的 `taskSync` 会在进入 JS 监听器之前收到 `Busy` 错误回复。同链的同步反调可以进入，处理器应当场回复。SDK 自动维护调用链，业务代码无需填写标识。独立的 `taskAsync` 会等当前 JS 调用栈退出后再派发。

构建两端后，从仓库根目录运行 `node client/typescript/test/multi-host.stress.mjs 120 1000`。脚本用四个独立的原生 Host 进程模拟两个 acad2024、一个 acad2026 和一个 revit。`crossPlugin` 用例再接入第二个插件进程，验证同链跨连接反调、`await` 后独立调用被拒绝和后续调用恢复。第一个参数是每组重叠轮数，每 12 轮覆盖所有有序宿主对。第二个参数是额外的四宿主建连轮数，省略时跳过建连压力测试。

在 macOS ARM64 上，4,000 次并行建连中首个 `sendAsync` 返回 `null` 的次数从 [修复前的 8 次](../docs/benchmarks/2026-12-30-multi-host.json) 降至 [修复后的 0 次](../docs/benchmarks/2026-12-30-multi-host-bind-fix.json)。脚本会检查 `firstCalls`，首次请求失败即使重试成功也会导致测试失败。脚本分别统计同步等待中进入监听器的次数 `waitingAtEntry` 和业务执行前拒绝的次数 `busy`。

## 原生模块

Client 绑定的 ABI 版本为 1，与 Host 的 C ABI 独立。加载器校验 `abiVersion()`、`envelopeVersion()` 和必需方法。当前平台缺少预构建文件时，`RuntimeClient` 可以回退到 HTTP 发现和 WebSocket。文件存在但加载失败或版本不匹配时，`init()` 会抛出错误。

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
