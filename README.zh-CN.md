[English](./README.md) | 简体中文

# RapidLink

[更新记录](CHANGELOG.zh-CN.md) · [性能基准](BENCHMARK.zh-CN.md)

`RapidLink` 是一个**独立自包含、零业务序列化耦合**的跨语言、跨进程 / Web / WASM 高性能二进制信封通信运行时，专为桌面端 CAD / CAE / DCC 工业引擎、多进程微服务插件以及浏览器 / WebAssembly 协同应用设计。

---

## 设计理念：跨进程隔离下的“模拟同进程插件”模型

`RapidLink` 的定位是**方便宿主随时集成的轻量级通信底座 SDK**，而不是捆绑业务规则、进程守护或文档事务的重型插件平台。在桌面 CAx / 工业软件场景中，它采用类 **AutoCAD ObjectARX** 的心智模型——**在保留跨语言接入与外部插件防崩溃隔离的前提下，尽量模拟同进程插件的直接调用体验**：

### 1. 底座职责边界
- **底座负责**本机宿主发现、Envelope v1 编解码、同步/异步/流/事件调度、共享内存加速与平滑降级、未捕获异常自动错误回传、对端崩溃/主动断连时的内部资源清理与 `onClose` 事件通知。
- **上层接入方负责（业务与治理）**：业务载荷序列化格式、插件进程拉起与守护/重启策略、权限与会话治理、几何/文档句柄生命周期、撤销/重做（Undo/Redo）以及文档事务边界。

### 2. 类 ObjectARX 的“模拟同进程”执行语义
- **原生业务调用没有强制超时**。长时间的几何计算可以一直运行。正常回复、错误回复、取消、断连或销毁都会结算等待项，同一项至多完成一次。如果对端保持连接且业务没有回复或取消，调用会继续等待。
- **快通道故障处理**。握手阶段升级失败可回退到 WebSocket。启用后遇到无法确定帧边界的版本或长度错误，会关闭该连接、结束在途等待。运行时不会重发可能已执行的 CAD 命令。其他连接继续工作。
- **调用期占用宿主主线程与双向嵌套重入自洽**：插件执行命令与传输大块数据期间阻塞宿主主线程符合同进程插件的预期语义；借助主线程安全嵌套同步等待（`runtime_sync_*` / `sendRequestSync`）与 `isInSyncWait()` / `isWaitingSync()` 状态感知，插件可以在宿主同步等待自己返回的过程中反向同步读写宿主状态，形成与同进程回调一致的调用栈。
- **背压与排队**。共享内存单槽最多传输 1 MiB，单帧上限 64 MiB。宿主等待大帧写入时可以代收对端的入站数据，退出发送后按序派发。待发和暂存队列没有总字节上限，持续生产快于消费会增加内存占用。

### 3. 防崩溃隔离、单次完成与异常穿透
- **断连通知与调用返回**。插件断连时，宿主立即停止发送并解除该连接的同步等待。同步栈退出后，宿主先交付已匹配的异步回复，再通知仍在等待的请求失败，清理订阅并触发 `onClose(clientId)`。期间 `clientInfo(clientId)` 仍可查询身份，`onClose` 返回后移除记录。同步调用按嵌套顺序逐层返回失败。例如在 A → B → A 中，A 断连后，内层 A 先返回失败，B 完成后外层 A 才返回失败。宿主也可从监控或 UI 线程调用 `runtime_close_client(clientId)` 主动断开单个客户端，唤醒正在同步等待的主线程。
- **客户端关闭与销毁**。正常断连或调用 `adapter.close()` 时，已匹配的回复和未完成请求的失败回调先于 `onClose` 派发。显式 `destroy()` 会在返回前将尚未交付的专属回调和异步请求以 `null` 结算一次。Promise 的 `then` 和 `await` 续体仍由 JS 微任务调度。
- **单次回复与错误显式穿透**：入站期望回执的请求/流/事件按 `(clientId, id, seq)` 严格保证单次完成，防止重复回包串乱上层状态；业务监听器未捕获的同步异常与 JS Promise 异步拒绝会自动转为 `RESPONSE | ERROR`（`0x04`）回传调用方，避免对端在无超时语义下永久互等。
- **单帧上限**为 64 MiB，扣除 48 字节包头后，载荷最多为 67,108,816 字节。共享内存、WebSocket 和浏览器同步 XHR 均使用此限制。同步 XHR 按完整帧分批上传，每批最多 64 MiB。

---

## 核心特色（Why RapidLink）

### 1. Envelope v1 定长包头与不透明载荷

[Envelope](envelope/README.zh-CN.md) 提供独立的 C++、C#、Python 和 TypeScript 实现。原生 Host 与 Client 继续静态链接 C++ 版本。通过 SDK 收发业务载荷时无需手工添加或解析包头。
- **完全不透明载荷**：零 `rapidbuf` / FlatBuffers / Protobuf 绑定，业务 `payload` 视为纯二进制字节流，可自由承载任意序列化格式或原始几何/点云/图像缓冲区。
- **固定 48 字节包头**。RapidLink 仅支持 Envelope v1。包头采用小端序，按 8 字节对齐，前 4 字节为 `uint32` 版本号，值固定为 `1`。字段可按偏移直接读取，`envelope_encode_header` 和 `writeEnvelopeHeader` 可将包头写入预分配的缓冲区。
- **消息和控制位**。五类消息（`REQUEST`、`RESPONSE`、`STREAM`、`CANCEL`、`EVENT`）配合 `OPEN`、`END`、`EXPECT_REPLY`、`ERROR` 和 `SYNC` 控制位。客户端使用奇数 ID，宿主使用偶数 ID。
- **业务 `flag` 零占用**：`0xFFFF0000..0xFFFFFFFF` 保留给内部控制任务（按“一个任务一个类”声明于 `protocol/core/` 与 `task/core/`，统一使用标准 UTF-8 JSON），`0x00000000..0xFFFEFFFF` 完整归还业务层。

### 2. 跨进程 / Web / WASM 三栖自适应透明加速
- **原生 Fast Track 共享内存**。原生客户端完成 WebSocket 握手后，自动尝试升级到独占的共享内存通道。[原生共享内存布局](common/shared-memory/native-layout.h)为请求和回复各分配一个 1 MiB 槽，按 128 字节缓存行对齐。单帧载荷不超过 1,048,528 字节时，包头和载荷可一次写入单槽，超过后分片传输。宿主空闲时等待事件，回复积压时由客户端归还槽位触发续发。共享内存不可用时继续使用 WebSocket。
- **WASM 多槽通信**。虚拟端口从 `100001` 起分配。`SharedArrayBuffer` 支持 1 到 32 个客户端，Worker 可同步等待。无法使用共享内存时，宿主引导脚本可配置 `isSab: false`，应用需在调用高级入口的 `registerLocalHost` 时传入 `createChannel` 工厂，提供配套的 `postMessage` 通道。
- **双入口条件导出**：`@rapidlink/client` 通过 `"import"`（Node.js / Electron 原生加载器优先）与 `"browser"`（**零 `node:*` 引用**，同端口 HTTP 发现 + WebSocket + WASM SAB）暴露一致的客户端 API。`RuntimeClient` 负责发现宿主和注册实例，插件通过每条连接的 [RuntimeAdapter](client/typescript/README.zh-CN.md#按连接使用-runtimeadapter) 收发业务消息。按连接 ID 操作的 `ChannelClient` 位于 `@rapidlink/client/advanced`。

### 3. 主线程上的同步嵌套与异步回复

- **同步按调用栈执行**。CAD 同步调用 A 时允许 A 反向调用。若 CAD 在处理 A 的请求时同步调用 B，先处理 B 的反向调用，再恢复 A。其他连接的独立异步业务延期派发，独立同步请求收到 `Busy`。
- **同步嵌套上限为 64 层**。宿主和客户端 JS 线程各自计数。第 65 层请求在发送前失败，已有调用仍可逐层返回。原生快通道普通派发保留 200 µs 空闲探测窗口，按批检查 2 ms 预算。预算只限制连续派发，不会中断业务回调或给同步调用设定超时。
- **父调用按接收顺序恢复**。B 运行期间，若 A 先修改颜色再查询，恢复 A 时先派发修改，再派发查询。A 提前回复时，宿主先处理该回复之前属于本层的业务，再交付回复。途中触发的新同步调用仍优先完成。
- **异步请求与回调**。正常调度时允许多个请求同时在途。Host 和 Client 在同步等待、业务处理器或异步完成回调内提交的独立异步请求先登记，回到正常调度后再发送。回复仍按 `(clientId, id, seq)` 立即匹配，完成回调和 `onReply` 按接收顺序延期派发。单向消息直接发送。同一条流或订阅后续的单向帧、同步帧会先带出其依赖的前序帧。
- **取消与回复**。取消同步父调用后仍需等子调用退出。取消异步请求时立即撤销等待项和排队发送，专属回调在正常调度时收到空结果。Host 只将匹配到无专属回调的异步回复交给 `onReply`。取消不会强制中断远端代码。
- **跨插件反调**。在 `AutoCAD → 插件 X → Revit → 插件 Y → AutoCAD` 中，只要每一步都是直接同步调用，AutoCAD 等待 X 时就可以处理 Y 的同链反调。若 Revit 在 `await` 后才同步调用 Y，Y 回到仍在等待 X 的 AutoCAD 时会收到 `Busy`。回复和取消仍按原连接和任务标识匹配。
- **同步入口自动标记**。双方支持时，同步等待期间收到的独立异步请求会延期，即使请求已经在途。同步反调仍可进入，单向消息按原规则处理。同一条流或订阅的同步步进可以先派发它依赖的前序帧。业务代码沿用原接口和回调控制位。
- **同步调用链**。运行时为每次独立调用分配非零的 64 位 `causalityId`。处理器直接发起的同步调用沿用当前标识，包括跨宿主的嵌套调用。异步请求和 JS 在 `await` 后发起的调用开启新链。等待期间收到独立的同步请求时，接收方在进入业务前返回 `RESPONSE | ERROR`，载荷为 `Busy`。运行时不会自动重试。多次独立调用之间没有事务隔离。
- **两种宿主事件循环启动方式**：
  - `runtime_init`（默认）：自动接入原生主循环（Windows `HWND_MESSAGE` / macOS CFRunLoop 主循环）；
  - `runtime_init_external`：跨线程去重 `onWakeup` 通知 + 主线程 `runtime_poll()` 排空（适配 Node.js `uv_async_t`、游戏/CAD 渲染帧循环与单线程 WASM）。

### 4. 零副作用多环境宿主发现与内核级崩溃自愈
- **原生宿主端口选择与 WS/HTTP 复用**。启动时读取在线宿主表，从 `12500` 递增跳过已注册端口，最多尝试监听 30 个候选端口。每个宿主在同一端口承载 WebSocket 与 HTTP，内部保留 `GET /.rapidlink/v1/hosts`、`GET /.rapidlink/v1/info`（宿主发现）与 `POST /.rapidlink/v1/wheel`（浏览器同步长轮询），其余 HTTP 路由开放给业务层扩展。
- **本机宿主注册与发现**
  - [宿主写入端](host/src/host-manager/host-registry-writer.h)创建注册文件、持有存活锁并在退出时注销。宿主和原生客户端共用[注册表读取逻辑](common/host-registry/host-registry-reader.h)与[记录格式](common/host-registry/host-record.h)，按相同规则枚举在线宿主、清理失效记录并排序。
  - 注册失败不会中止宿主启动。宿主通过已有主循环最多重试两次，间隔依次为 100 ms 和 500 ms。宿主调用 `listHosts()` 或收到 `GET /.rapidlink/v1/hosts` 时，若缺少自身记录，会从内存补入返回列表并尝试恢复文件。
  - Native 客户端只枚举注册文件。注册目录持续不可写时，当前宿主仍可通过自身 HTTP 接口被发现，Native 客户端需等文件恢复。Windows 读取时若内容锁正忙，本轮会跳过该记录。
  - 锁文件路径按平台与用户隔离：Windows `%TEMP%\rapidlink\hosts\<pid>-<port>.json`、Linux `$XDG_RUNTIME_DIR/rapidlink/hosts/<pid>-<port>.json`、macOS/POSIX `<TMPDIR|/tmp>/rapidlink-<uid>/hosts/<pid>-<port>.json`（可通过 `RAPIDLINK_RUNTIME_DIR` 覆盖）；
  - 原生进程通过 POSIX `flock` / Windows `LockFileEx` 实现微秒级零网络探测发现与宿主互发现 `listHosts()`，绝不触发控制台报错或宿主伪 `onOpen`；进程崩溃（如 `SIGKILL`）后由内核自动释锁，并在下次枚举时自动清扫残留文件。
- **宿主与客户端元数据**。宿主使用 `hostType` 声明产品类型，宿主分配的 `clientId` 标识一次客户端连接。双方都可以附带最多 256 KiB 的 `metadata`。版本、插件标识和业务能力由上层 SDK 约定，RapidLink 按字节传递。
- **接口与传输**。C 结构体用 `metadataSize` 表示字节数。握手与宿主发现 JSON 使用 `metadata` 和 `metadataEncoding`（`utf8` 或 `base64`）。

### 5. C ABI v1 与语言绑定
- 宿主和客户端共用 C ABI v1，通信使用 Envelope v1。插件通过 `task`、`taskSync`、`taskAsync` 等入口决定是否等待回复。SDK 自动管理版本、同步标志和调用链。
- `runtime_envelope_t` 是独立的业务消息，只提供 `type`、`ctrl`、`id`、`seq`、`flag`、`payloadLen` 和 `payload`。下方 48 字节布局仅适用于传输协议。详见 [Host 业务消息](host/README.zh-CN.md#业务消息) 和 [Client 调用示例](client/typescript/README.zh-CN.md#业务调用)。
- [Host C 接口](host/include/runtime-sdk.h) 使用 `runtime_*`，[Client C 接口](client/include/client-sdk.h) 使用 `rl_client_*`。两个动态库各自编译同一套任务调度代码，可独立部署。两端的 `loader/c` 和 `loader/cpp` 支持 C99 和 C++98/03。
- C++、Python、C# 和 Node.js 均可通过 `RuntimeAdapter` 在一条连接上发送请求、流、事件、回复和取消。Host 负责监听和管理订阅，Client 负责发现、连接和发起订阅。连接 ID 是本地标识，两端的数值可以不同。
- 同步任务统一使用 `taskSync`。可由调用方提供接收缓冲区，容量足够时复用，未提供或容量不足时返回独立的完整回复。运行时只发送一次。复用前先处理上次结果，嵌套调用为每层准备独立的输出区。详见[原生接入](client/README.zh-CN.md#原生接入)。

### 6. 原生依赖随仓库提供
- `3rdparty/` 内置 `asio`、`websocketpp`、`rapidjson`、`nanotime` 和通用工具头文件，克隆即编。

---

## 协议架构与多端能力矩阵

### 48 字节 Envelope v1 包头与内部控制任务

| 偏移 | 字节 | 字段 | 类型 | 说明 |
| :--- | :--- | :--- | :--- | :--- |
| `0` | `4` | `version` | `uint32` | 协议版本号（v1 为 `1`） |
| `4` | `2` | `type` | `uint16` | 消息大类：`1=Request`, `2=Response`, `3=Stream`, `4=Event`, `5=Cancel` |
| `6` | `2` | `ctrl` | `uint16` | `0x0001=Open`、`0x0002=End`、`0x0004=Error`、`0x0008=Sync`、`0x0010=ExpectReply` |
| `8` | `8` | `id` | `uint64` | 任务/流/事件唯一标识（客户端奇数、宿主偶数） |
| `16` | `8` | `seq` | `uint64` | 流/事件帧序号（普通请求为 `0`，回复原样带回） |
| `24` | `8` | `causalityId` | `uint64` | 运行时自动管理的调用链标识 |
| `32` | `8` | `reserved` | `uint64` | 预留，运行时发送时置零 |
| `40` | `4` | `flag` | `uint32` | 业务标识（`0..0xFFFEFFFF` 归属业务层；`0xFFFF0000+` 内部保留） |
| `44` | `4` | `payloadLen` | `uint32` | 紧随包头的不透明业务载荷字节数 |

握手、任务和回复均使用同一套 Envelope v1 包头。载荷从偏移 `48` 开始，完整帧长为 `48 + payloadLen` 字节。`envelope_t` 中的 `payload` 指针仅在进程内使用。

`InitHost` 和 `InitClient` 在握手 JSON 中声明 `"syncFlag": true`。双方都声明支持时，同步请求、流帧和事件使用 `ExpectReply | Sync`，异步回执请求只用 `ExpectReply`。回复和取消不带 `Sync`。双方使用相同的消息编号和控制位时，任一端未声明 `syncFlag` 都会保留原有的重入行为。

内部高保留段控制任务（标准 UTF-8 JSON 载荷）：`InitHost`（`0xFFFF0001`）、`InitClient`（`0xFFFF0002`）、`QueryHostInfo`（`0xFFFF0003`）、`CreateFastChannel`（`0xFFFF0005`）、`CloseFastChannel`（`0xFFFF0006`）。

### 多语言 / 多环境支持矩阵

| 角色 | 运行环境 / 语言 | 发现方式 | 数据传输通道 | 同步阻塞等待 |
| :--- | :--- | :--- | :--- | :--- |
| **Host** | C / C++ / C# / Python / Node.js (`@rapidlink/host`) | OS 文件锁宿主表 + 同端口 HTTP | WebSocket + Fast Track 共享内存 | 支持（`runtime_sync_*`） |
| **Host** | Emscripten WASM Worker（`@rapidlink/host/wasm`） | 主线程虚拟宿主表（`100001+`） | `SharedArrayBuffer` 多槽或应用接入的 `postMessage` 通道 | 宿主侧非阻塞轮询 |
| **Client** | C / C++ / C# / Python | 本机宿主表或指定端口 | WebSocket + Fast Track 共享内存 | 支持 `rl_client_sync_*` |
| **Client** | Node.js & Electron（`@rapidlink/client`，内置 C++17 N-API 原生内核） | OS 文件锁宿主表（零网络探测）+ WASM 本地合并 | Fast Track 共享内存（升级失败回退 WS）+ WASM SAB | 支持（`sendSync` / `sendRequestSync`） |
| **Client** | 现代浏览器 / Web Worker（`@rapidlink/client` `browser`） | 从 `12500..12529` 的 HTTP 入口获取宿主表（可含更高端口）+ WASM 本地合并 | WebSocket + 同端口 HTTP 长轮询 + WASM SAB | 支持（原生宿主走 HTTP 长轮询 `sendSync`；Worker 内支持 SAB `sendSync`） |

---

## 性能实测概览

使用当前 48 字节 Envelope v1 包头在 **Apple M4**（macOS ARM64）与 **Intel Core i7-14700KF**（Windows x64）上测量了两个 Node.js 进程间的共享内存同步回显（详见[测量方法和逐轮数据](BENCHMARK.zh-CN.md#同步回显复测)）：

- **macOS ARM64 · Apple M4**（10 核、16 GiB，Node.js v24.22.1）：64 B 为 **1.276 µs**，单槽最大载荷 1,048,528 B 为 **147.288 µs**，双分片边界 1,048,529 B 为 **2,212.281 µs**，4 MiB 为 **8,323.472 µs**。
- **Windows x64 · Intel Core i7-14700KF**（20 核 28 线程、32 GiB DDR5-6400，Node.js v22.22.3）：64 B 为 **1.340 µs**，1,048,528 B 为 **218.450 µs**，1,048,529 B 为 **2,295.400 µs**，4 MiB 为 **8,492.600 µs**。

### Windows x64 快通道实测（Intel Core i7-14700KF）

在 Intel Core i7-14700KF（20 核 28 线程：8 性能核 + 12 能效核，性能核最高 5.60 GHz、32 GiB DDR5-6400）、Windows 11 Pro 26H2 x64（Build `26300.10251`、高性能电源模式）上测量，使用 48 字节 Envelope v1 包头、MSVC 14.44 Release C++ Host 与 Node.js v22.22.3 Client。以下为 64 B 载荷（限频与等待场景在 Client 启用 `timeBeginPeriod(1)`）。

| 负载 | 每秒完成次数 | P50（µs） | Host CPU | Client CPU |
| --- | ---: | ---: | ---: | ---: |
| 单连接空闲 15 秒 | — | — | 0.0002% | 0.0018% |
| 普通同步，60 Hz | 60 | 57.300 | 0.82% | 0.96% |
| 嵌套同步，60 Hz | 60 | 94.100 | 1.08% | 1.21% |
| 嵌套同步，100 Hz | 100 | 93.400 | 1.81% | 1.92% |
| 嵌套同步，60 Hz 每批 20 次 | 1,200 | 17.800 | 3.48% | 4.26% |
| 嵌套同步，60 Hz 反调内等待约 1 ms | 60 | 1,188.500 | 3.86% | 2.64% |
| 普通同步满载 | 2,217,991 | 0.410 | 99.06% | 100.36% |
| 串行异步满载 | 564,107 | 1.610 | 97.89% | 106.06% |
| 嵌套同步满载 | 62,828 | 14.800 | 94.61% | 118.21% |

每批 20 次时，首条嵌套调用的 P50 为 96.500 µs，其余 19 条为 17.400 µs。使用高精度等待定时器（`CreateWaitableTimerExW`）时，Host 主线程 16 ms 定时器在三轮 2.5 秒同步满载下分别触发 155、156、155 次，最长间隔 18.640 ms（0 次超过 33 ms）。详见 [Windows x64 完整报告](BENCHMARK.zh-CN.md#2027-01-01-windows-x64-快通道实测) 和 [逐轮采样 CSV](docs/benchmarks/2027-01-01-windows-x64.csv)。

### macOS ARM64 快通道实测（Apple M4）

在 Apple M4（10 核、16 GiB）、macOS 26.6.2 arm64 上测量，使用 48 字节 Envelope v1 包头、独立 C++ Release Host 与 Node.js v24.22.1 Client，通过本机共享内存跨进程通信。以下为 64 B 载荷。

一次嵌套调用按 `Client → Host → Client → Host` 发起三次同步请求，逐层返回后计一次。P50 从最外层发起计到最终返回。**CPU 100% 表示占用一个逻辑核**，每列统计该进程的全部线程。

| 负载 | 每秒完成次数 | P50（µs） | Host CPU | Client CPU |
| --- | ---: | ---: | ---: | ---: |
| 单连接空闲 15 秒 | — | — | 0.0002% | 0.0040% |
| 普通同步，60 Hz | 60 | 114.625 | 1.66% | 1.74% |
| 嵌套同步，60 Hz | 60 | 230.375 | 2.30% | 2.42% |
| 嵌套同步，100 Hz | 100 | 194.041 | 3.55% | 3.33% |
| 嵌套同步，60 Hz 每批 20 次 | 1,200 | 16.750 | 4.35% | 5.48% |
| 嵌套同步，60 Hz 反调内等待约 1 ms | 60 | 1,521.875 | 5.17% | 2.73% |
| 普通同步满载 | 2,601,053 | 0.417 | 99.80% | 100.63% |
| 串行异步满载 | 814,060 | 1.167 | 98.95% | 109.99% |
| 嵌套同步满载 | 249,549 | 3.250 | 99.05% | 195.19% |

每批 20 次时，首条嵌套调用的 P50 为 207.416 µs，其余 19 条为 16.583 µs。评估偶发交互时应参考单次限频数据。持续同步满载时，Host 主线程的 16 ms 定时器在三轮 2.5 秒测试中从修复前的 2、3、0 次恢复至每轮 156 次。该指标只反映主循环获得的调度机会。真实商业 CAD 内的输入、重绘及 CPU 负载仍需单独验证。

详见[完整基准与 CPU 数据](BENCHMARK.zh-CN.md)、[主线程响应与延迟回复](BENCHMARK.zh-CN.md#嵌套等待与主线程响应)、[Windows 逐轮采样 CSV](docs/benchmarks/2027-01-01-windows-x64.csv) 和 [macOS 逐轮采样 CSV](docs/benchmarks/2026-12-30.csv)。

---

## 目录结构

```text
rapidlink/
├── CMakeLists.txt                   # 顶层独立 CMake 聚合构建入口
├── BENCHMARK.md                     # 全栈性能基准测试报告
├── LICENSE                          # Apache-2.0 许可证
├── 3rdparty/                        # 仓库内置头文件依赖（asio, websocketpp, rapidjson, nanotime, utils）
├── common/
│   ├── protocol/                     # 控制协议、业务结构和 C++ 连接适配器
│   ├── task/                         # 同步调用栈、异步回复、流、事件、取消
│   ├── dispatch/                     # 监听快照、外部唤醒、C# 和 Python 公共实现
│   ├── shared-memory/                # 共享内存布局
│   └── host-registry/                # 宿主记录、枚举和快照
├── envelope/                         # 独立的 Envelope v1 编解码器
│   ├── include/                      # C++ 公开接口
│   ├── src/
│   ├── csharp/
│   ├── python/
│   ├── typescript/
│   └── tests/fixtures/               # 四种语言共用的线格式样本
├── host/
│   ├── include/
│   ├── loader/
│   ├── src/
│   ├── csharp/
│   ├── python/
│   └── typescript/
└── client/
    ├── include/
    ├── loader/
    ├── src/
    ├── csharp/
    ├── python/
    └── typescript/
```

---

## 独立编译与测试

### 在仓库根目录使用 npm

使用 CMake 3.21 或更高版本和本机 C/C++ 工具链。常规 CI 使用 Node.js 24，Windows x86 候选包使用 32 位 Node.js 22 构建和验收。首次构建时运行 `npm run setup`，按各自的锁文件安装 Envelope、Host 和 Client 的 TypeScript 依赖。缺少 Node 头文件或 Windows 导入库时，可先运行 `npm run setup:headers`，也可通过环境变量 `NODE_HEADER_ROOT` 指向已有的 node-gyp 缓存目录。

| 命令 | 用途 |
| --- | --- |
| `npm run build` | 构建当前架构的 Release 原生 SDK、两端 Node 扩展和三个 TypeScript 包 |
| `npm run build:macos` | 在 macOS 构建 arm64 和 x64 两套原生产物，再构建 TypeScript 包 |
| `npm run build:windows` | 在 Windows 使用 VS 2022 构建 x64 和 x86，需要 `x64/node.lib` 和 `ia32/node.lib`，随后构建 TypeScript 包 |
| `npm run build:windows:arm64` | 在 Windows 上单独构建 ARM64 SDK、两端扩展和 TypeScript 包 |
| `npm run build:linux` | 在 macOS、Windows 或 Linux 上构建 Linux x64、ARM64 的 SDK 和两端扩展，最后构建一次 TypeScript 包 |
| `npm run native:linux:x64`、`npm run native:linux:arm64` | 只为一种 Linux 架构构建原生产物。32 位 x86 可单独运行 `npm run native:linux:x86` |
| `npm run build:native`、`npm run build:native:debug` | 只编译当前架构的原生库和扩展，分别使用 Release 和 Debug |
| `npm run build:typescript` | 只编译 TypeScript，也可单独运行 `build:envelope`、`build:host` 或 `build:client` |
| `npm test` | 构建并运行本机 CTest、三个 TypeScript 包的测试及本地与 npm 版 Envelope 的互操作测试 |
| `npm run pack:check` | 检查三个 npm 包的版本、入口、类型声明、许可证和原生文件清单 |
| `npm run test:pack` | 在独立临时目录安装并测试 Envelope、Host 和 Client 的实际 npm 包 |

原生 SDK 安装到 `dist/<系统>-<架构>/`，Debug 目录另加 `-debug` 后缀。Release 扩展同步到 Host 和 Client 各自的 `typescript/prebuilds/`，TypeScript 产物位于各包的 `typescript/dist/`。原生编译默认并行 4 个任务，可通过 `CMAKE_BUILD_PARALLEL_LEVEL` 调整。

#### 交叉编译 Linux

Linux 同架构构建沿用本机编译器。跨系统或跨架构时使用 [Zig](https://ziglang.org/download/)（已验证 0.16.0），将 `zig` 加入 `PATH` 或将 `ZIG` 环境变量设为可执行文件的完整路径。macOS 和 Linux 使用 Make，Windows 需要 [Ninja](https://ninja-build.org/) 在 `PATH` 中。Node 头文件取自构建机，Windows 上编译 Linux 目标无需链接 `node.lib`。

交叉编译目标为 glibc Linux，扩展引用的 glibc 版本以 2.17 为上限。Node 本身仍有独立的系统要求。Alpine 等 musl 环境需要单独构建。Linux x86 需要 32 位 Node，未纳入默认组合。只构建单个扩展时，在 `host/typescript` 或 `client/typescript` 中运行相同的 `native:linux:*` 脚本。

#### Windows ARM64

Host 和 Client 的 npm 包均内置 Windows ARM64 扩展。使用 ARM64 版 Node.js 或 Electron 时，加载器会自动选择该扩展。

从源码构建时，在 Windows x64 或 ARM64 上安装 Visual Studio 的 C++ ARM64 构建工具和 Windows SDK。构建脚本会检测本机 CMake 和 Visual Studio 支持的工具集。在仓库根目录运行

```powershell
npm run setup:headers -- --arch=arm64
npm run build:windows:arm64
```

使用自定义 `NODE_HEADER_ROOT` 时，目录下应包含 `include/node/node_api.h` 和 `arm64/node.lib`。只构建原生部分可运行 `npm run native:windows:arm64`。ARM64 为单独入口，原有 `build:windows` 仍构建 x64 和 x86。扩展跟随 Node 或 Electron **进程**的架构，Windows ARM 设备上以 x64 模式运行的进程会加载 x64 扩展。

### 1. 原生库与 C / C++ / Python 测试

顶层构建和单独构建 `host/` 或 `client/` 都会自动引入 [`RapidLink::Common`](common/README.zh-CN.md)。`RapidLink::Tasks` 将调度源码编入每个运行时，部署时无需额外的公共动态库。单独编译 `envelope/` 不依赖 `common/`。

顶层 `CMakeLists.txt` 提供如下构建选项：
- `RAPIDLINK_BUILD_HOST`（默认 `ON`）：构建 `RapidLink::Host` 动态库及 C/C++/Python/C# 测试
- `RAPIDLINK_BUILD_HOST_NODE`（默认 `OFF`）：构建 `@rapidlink/host` 的 Node-API 原生扩展 `runtime_node`
- `RAPIDLINK_BUILD_CLIENT` 默认开启，构建独立的 `RapidLink::Client` 动态库。Emscripten 构建跳过此目标。
- `RAPIDLINK_BUILD_CLIENT_NODE`（默认 `OFF`）：构建 `@rapidlink/client` 的 Node-API 原生扩展 `node_native`
- `BUILD_TESTING`（默认 `ON`）：启用 CTest 单元测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
cmake --install build --prefix ./dist/local
```

如需同时编译两个 Node-API 扩展（产物自动拷贝至对应 `typescript/prebuilds/`）：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DRAPIDLINK_BUILD_HOST_NODE=ON -DRAPIDLINK_BUILD_CLIENT_NODE=ON
cmake --build build --parallel
```

首版 Host 和 Client 的 npm 包各包含七个原生扩展。macOS 和 Linux 提供 x64、ARM64，Windows 提供 x64、x86、ARM64。加载器按 Node.js 或 Electron 进程的架构选择文件。

仓库保留两端 `typescript/prebuilds/` 中的预编译文件供本地使用。[npm 候选包工作流](.github/workflows/npm-candidates.yml) 由手动触发，检出源码时会排除这些文件。每个任务只上传为当前架构新编译的 Host 和 Client 扩展。CI 将汇总后生成的同一套归档分发给七个目标环境安装验收，不会发布到 npm。

本地运行 `npm run pack:check` 默认检查当前平台是否可用。显式设置 `RAPIDLINK_PACKAGE_TARGETS` 后，两个包的实际平台必须与清单完全一致，缺失或多余的架构都会报错。检查还会核对加载器版本、文件名和二进制架构。

`npm run pack:release` 和 Host、Client 的 `prepublishOnly` 都要求显式提供清单。以下命令适用于仓库中的七个平台和架构组合。测试归档时请使用打包命令输出的绝对目录。

```sh
export RAPIDLINK_PACKAGE_TARGETS=macos-arm64,macos-x64,linux-x64,linux-arm64,win-x64,win-x86,win-arm64
npm run pack:check
npm run pack:release
RAPIDLINK_TEST_PACKAGES=/path/to/build/npm-candidate-xxxxxx npm run test:pack
```

Host 和 Client 包在根目录包含 `LICENSE` 和 `THIRD-PARTY-NOTICES.txt`。JavaScript 产物附带源映射，Node.js 可用 `--enable-source-maps` 定位到 TypeScript 代码。

原生代码统一使用 clang-format 23.1.8。安装 `python -m pip install clang-format==23.1.8` 后执行 `python scripts/format-native.py` 检查，加 `--write` 可格式化自有代码。安装两个 SDK 后可用 `python -I scripts/check-install.py ./dist/local` 校验文档路径和 Python 加载行为。

独立 Envelope 包的 Python 和 .NET 构建方式见 [Envelope 发包检查](envelope/README.zh-CN.md#独立包检查)。

安装后请保留 `include/` 与 `loader/` 的相对路径。Python 随所用端的模块一起部署 `_rapidlink_runtime.py`。C# 项目只需编入一份 `RuntimeEndpoint.cs`，按需加入 `RuntimeSdk.cs` 或 `RapidLinkClient.cs`。源码树中的公共实现位于 `common/dispatch/`。现代 .NET 使用 `NativeLibrary`，旧版 .NET Framework 使用 Windows DLL 加载接口。

双端测试包含 `rapidlink.native-client`、匹配系统架构的 Python 测试和可选的 .NET 8 测试。CMake 能找到 .NET 8 SDK 时自动启用托管测试。

顶层 CTest 的 `rapidlink.transport` 使用真实的本机共享内存，覆盖 WebSocket 批处理顺序、同槽多帧重入、版本错误和停读后连续 4,096 帧的有序交付。Windows 等多配置生成器请为构建命令追加 `--config Release`，为 CTest 追加 `-C Release`。

### 2. TypeScript 包构建与端到端测试

Client 依赖 `@rapidlink/envelope@^1.2.0`，锁文件记录 1.2.0。CI 用 `node --test tests/envelope-interop.mjs` 验证 npm 上的版本和仓库源码能相互编解码。联合验收通过 `RAPIDLINK_TEST_PACKAGES` 安装同一批次的三个候选包。

更新 Envelope 依赖时，先发布 Envelope，确认 npm 可以安装新版本后，再更新 Client 的依赖清单和锁文件。重新运行集成测试和打包检查后再发布 Client。

```bash
# 1. @rapidlink/host（如需重建当前平台原生扩展，可执行对应 native:* 脚本，如 npm --prefix host/typescript run native:macos:arm64）
npm --prefix host/typescript ci
npm --prefix host/typescript test

# 2. @rapidlink/client（如需重建当前平台原生扩展，可执行对应 native:* 脚本，如 npm --prefix client/typescript run native:macos:arm64）
npm --prefix client/typescript ci
npm --prefix client/typescript run test:integration
```
