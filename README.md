# RapidLink

`RapidLink` 是一个**独立自包含、零业务序列化耦合**的跨语言、跨进程 / Web / WASM 高性能二进制信封通信运行时，专为桌面端 CAD / CAE / DCC 工业引擎、多进程微服务插件以及浏览器 / WebAssembly 协同应用设计。

---

## 设计理念：跨进程隔离下的“模拟同进程插件”模型

`RapidLink` 的定位是**方便宿主随时集成的轻量级通信底座 SDK**，而不是捆绑业务规则、进程守护或文档事务的重型插件平台。在桌面 CAx / 工业软件场景中，它采用类 **AutoCAD ObjectARX** 的心智模型——**在保留跨语言接入与外部插件防崩溃隔离的前提下，尽量模拟同进程插件的直接调用体验**：

### 1. 底座职责边界
- **底座负责（纯通信与隔离）**：本机宿主发现、32 字节二进制信封编解码、同步/异步/流/事件调度、共享内存加速与平滑降级、未捕获异常自动错误回传、对端崩溃/主动断连时的内部资源清理与 `onClose` 事件通知。
- **上层接入方负责（业务与治理）**：业务载荷序列化格式、插件进程拉起与守护/重启策略、权限与会话治理、几何/文档句柄生命周期、撤销/重做（Undo/Redo）以及文档事务边界。

### 2. 类 ObjectARX 的“模拟同进程”执行语义
- **无强制业务 RPC 超时**：如同进程函数调用不会因为一次重型几何求交、网格划分或仿真计算耗时较长而在中途“超时返回”一样，原生通道**不设业务 RPC 超时**。每个等待项最终由正常回复、错误回复（`ENVELOPE_CTRL_ERROR`）、显式取消（`CANCEL`）、宿主主动断开（`runtime_close_client`）、对端进程退出或运行时销毁中的一种结果确定性结算。
- **调用期占用宿主主线程与双向嵌套重入自洽**：插件执行命令与传输大块数据期间阻塞宿主主线程符合同进程插件的预期语义；借助主线程安全嵌套同步等待（`runtime_sync_*` / `sendRequestSync`）与 `isInSyncWait()` / `isWaitingSync()` 状态感知，插件可以在宿主同步等待自己返回的过程中反向同步读写宿主状态，形成与同进程回调一致的调用栈。
- **背压排队不设上限、阻塞写期间双向排空**：原生共享内存通道的待发队列与阻塞发送期暂存的入站队列**不设人为字节上限**，也不向业务层返回“队列满/忙”迫使上层编写复杂的流控重试状态机；大包阻塞写入等待期间会自动搬运对端入站槽数据，从机制上杜绝双端互相写满导致的死锁。

### 3. 防崩溃隔离、单次完成与异常穿透
- **断连通知与调用返回**。插件断连时，宿主立即停止发送并解除该连接的同步等待。同步栈退出后，宿主先交付已匹配的异步回复，再通知仍在等待的请求失败，清理订阅并触发 `onClose(clientId)`。期间 `clientInfo(clientId)` 仍可查询身份，`onClose` 返回后移除记录。同步调用按嵌套顺序逐层返回失败。例如在 A → B → A 中，A 断连后，内层 A 先返回失败，B 完成后外层 A 才返回失败。宿主也可从监控或 UI 线程调用 `runtime_close_client(clientId)` 主动断开单个客户端，唤醒正在同步等待的主线程。
- **客户端关闭与销毁**。正常断连或 `closeChannel()` 时，已匹配的回复和未完成请求的失败回调先于 `onClose` 派发。显式 `destroy()` 会在返回前将尚未交付的专属回调和 `sendAsync` 请求以 `null` 结算一次。Promise 的 `then` 和 `await` 续体仍由 JS 微任务调度。
- **单次回复与错误显式穿透**：入站期望回执的请求/流/事件按 `(clientId, id, seq)` 严格保证单次完成，防止重复回包串乱上层状态；业务监听器未捕获的同步异常与 JS Promise 异步拒绝会自动转为 `RESPONSE | ERROR`（`0x04`）回传调用方，避免对端在无超时语义下永久互等。
- **单帧上限**为 64 MiB，包含信封头。共享内存、WebSocket 和浏览器同步 XHR 均使用此限制。同步 XHR 按完整帧分批上传，每批最多 64 MiB。

---

## 核心特色（Why RapidLink）

### 1. 零业务 Schema 耦合的纯 32 字节定长信封
- **完全不透明载荷**：零 `rapidbuf` / FlatBuffers / Protobuf 绑定，业务 `payload` 视为纯二进制字节流，可自由承载任意序列化格式或原始几何/点云/图像缓冲区。
- **可演进版本前缀 + $O(1)$ 定长头**：所有帧固定前 4 字节为小端 `uint32` 协议版本号；`v1` 采用 **32 字节、8 字节对齐**小端信封头，支持 $O(1)$ 字段直读、零 `DataView` 纯位运算编解码及零对象分配热路径（`envelope_encode_header` / `writeEnvelopeHeader` / `readEnvelopePayload`）。
- **消息和控制位**。五类消息（`REQUEST`、`RESPONSE`、`STREAM`、`CANCEL`、`EVENT`）配合 `OPEN`、`END`、`EXPECT_REPLY`、`ERROR` 和 `SYNC` 控制位。客户端使用奇数 ID，宿主使用偶数 ID。
- **业务 `flag` 零占用**：`0xFFFF0000..0xFFFFFFFF` 保留给内部控制任务（按“一个任务一个类”声明于 `protocol/core/` 与 `task/core/`，统一使用标准 UTF-8 JSON），`0x00000000..0xFFFEFFFF` 完整归还业务层。

### 2. 跨进程 / Web / WASM 三栖自适应透明加速
- **原生 Fast Track 共享内存**。原生客户端完成 WebSocket 握手后，自动尝试升级到独占的共享内存通道。[原生共享内存布局](common/shared-memory/native-layout.h)为请求和回复各分配一个 1 MiB 槽，按 128 字节缓存行对齐。单帧在 1 MiB 内可直接写入，超过后分片传输，最大 64 MiB。宿主空闲时等待事件，回复积压时由客户端归还槽位触发续发。共享内存不可用时继续使用 WebSocket。
- **WASM `SharedArrayBuffer` 多槽直通**：通过虚拟端口 `100001+` 与操作系统 TCP 端口物理隔离，支持 `1..32` 并发客户端多槽共享内存（Worker `Atomics.wait` 同步 `sendSync` + 主线程 `Atomics.waitAsync` 异步 `sendAsync`），无 COOP/COEP 跨源隔离环境自动降级为 `postMessage` 槽位桥。
- **双入口条件导出**：`@rapidlink/client` 通过 `"import"`（Node.js / Electron 原生加载器优先）与 `"browser"`（**零 `node:*` 引用**，同端口 HTTP 发现 + WebSocket + WASM SAB）暴露一致的 `RuntimeClient` API。

### 3. 主线程上的同步嵌套与异步回复

- **同步按调用栈执行**。CAD 同步调用 A 时允许 A 反向调用。若 CAD 在处理 A 的请求时同步调用 B，先处理 B 的反向调用，再恢复 A。其他连接的独立业务延期派发。
- **同步嵌套上限为 64 层**。宿主和客户端 JS 线程各自计数。第 65 层请求在发送前失败，已有调用仍可逐层返回。原生快通道普通派发保留 200 µs 空闲探测窗口，按批检查 2 ms 预算。预算只限制连续派发，不会中断业务回调或给同步调用设定超时。
- **父调用按接收顺序恢复**。B 运行期间，若 A 先修改颜色再查询，恢复 A 时先派发修改，再派发查询。A 提前回复时，宿主先处理该回复之前属于本层的业务，再交付回复。途中触发的新同步调用仍优先完成。
- **异步请求与回调**。正常调度时允许多个请求同时在途。Host 和 Client 在同步等待、业务处理器或异步完成回调内提交的独立异步请求先登记，回到正常调度后再发送。回复仍按 `(clientId, id, seq)` 立即匹配，完成回调和 `onReply` 按接收顺序延期派发。单向消息直接发送。同一条流或订阅后续的单向帧、同步帧会先带出其依赖的前序帧。
- **取消与回复**。取消同步父调用后仍需等子调用退出。取消异步请求时立即撤销等待项和排队发送，专属回调在正常调度时收到空结果。Host 只将匹配到无专属回调的异步回复交给 `onReply`。取消不会强制中断远端代码。
- **跨插件依赖**。若 A 的同步处理依赖 B 反向访问 CAD，应由 CAD 同步嵌套调用 B。单独向 B 发送异步请求不会开放 B 的反向调用权限。`runtime_is_in_sync_wait()` 可用于判断回调是否处于同步等待期间。
- **同步入口自动标记**。双方支持时，同步等待期间收到的独立异步请求会延期，即使请求已经在途。同步反调仍可进入，单向消息按原规则处理。同一条流或订阅的同步步进可以先派发它依赖的前序帧。业务代码沿用原接口和回调控制位。
- **隔离范围**。`Sync` 表示发送方正阻塞等待回复。两个独立同步请求仍可能相互重入，多次独立调用之间也没有事务隔离。
- **两种宿主事件循环启动方式**：
  - `runtime_init`（默认）：自动接入原生主循环（Windows `HWND_MESSAGE` / macOS GCD 主队列）；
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

### 5. 纯 C ABI v2 跨编译器基石与五语言对称 SDK
- C ABI v2 精简了 `runtime_client_info_t` 的布局。请一起更新宿主库、加载器和语言绑定，并重新编译直接链接的调用方。Envelope 仍为 v1。
- 动态库仅导出 **29 个纯 C 函数**（8 字节显式对齐结构体，零 STL / CRT 跨编译器耦合）；
- 提供 `host/loader/c` 与 `host/loader/cpp` 动态加载器，头文件严格兼容 **C99 与 C++98/03**（支持 VS2010+ 等老旧工业宿主按需加载）；
- 在 **C、C++、TypeScript/Node.js、C#（.NET）、Python（纯标准库 `ctypes`）** 五种宿主语言上提供严格对称的 `RuntimeHost` 面向对象接口。

### 6. 完全自包含、零外部仓库依赖
- `3rdparty/` 内置 `asio`、`websocketpp`、`rapidjson`、`nanotime` 和通用工具头文件，克隆即编。

---

## 协议架构与多端能力矩阵

### 32 字节 Envelope v1 包头与内部控制任务

| 偏移 | 字节 | 字段 | 类型 | 说明 |
| :--- | :--- | :--- | :--- | :--- |
| `0` | `4` | `version` | `uint32` | 协议版本号（v1 为 `1`） |
| `4` | `2` | `type` | `uint16` | 消息大类：`1=Request`, `2=Response`, `3=Stream`, `4=Event`, `5=Cancel` |
| `6` | `2` | `ctrl` | `uint16` | `0x0001=Open`、`0x0002=End`、`0x0004=Error`、`0x0008=Sync`、`0x0010=ExpectReply` |
| `8` | `8` | `id` | `uint64` | 任务/流/事件唯一标识（客户端奇数、宿主偶数） |
| `16` | `8` | `seq` | `uint64` | 流/事件帧序号（普通请求为 `0`，回复原样带回） |
| `24` | `4` | `flag` | `uint32` | 业务标识（`0..0xFFFEFFFF` 归属业务层；`0xFFFF0000+` 内部保留） |
| `28` | `4` | `payloadLen` | `uint32` | 紧随包头的不透明业务载荷字节数 |

**升级时请同时更新 Host、Client、原生扩展和 `@rapidlink/envelope`。** 当前 V1 已重排 `Event`、`Cancel` 和三个控制位，包头长度与版本号保持不变。握手无法区分重排前后的编码，混用时可能把单向事件当作取消帧。

建立连接时，Host 和 Client 各自按本地最高 Envelope 版本发送初始化包。低版本端忽略更高版本的首包，等待对端补发。高版本端成功解码较低版本的初始化包后，按该版本重新编码并补发自己的初始化包。同版本无需补发。后续任务、回复和共享内存升级使用各连接协商出的版本。当前仅实现 V1，新增版本时需要保留拟支持的低版本编解码器。

`InitHost` 和 `InitClient` 在握手 JSON 中声明 `"syncFlag": true`。双方都声明支持时，同步请求、流帧和事件使用 `ExpectReply | Sync`，异步回执请求只用 `ExpectReply`。回复和取消不带 `Sync`。双方使用相同的消息编号和控制位时，任一端未声明 `syncFlag` 都会保留原有的重入行为。

内部高保留段控制任务（标准 UTF-8 JSON 载荷）：`InitHost`（`0xFFFF0001`）、`InitClient`（`0xFFFF0002`）、`QueryHostInfo`（`0xFFFF0003`）、`CreateFastChannel`（`0xFFFF0005`）、`CloseFastChannel`（`0xFFFF0006`）。

### 多语言 / 多环境支持矩阵

| 角色 | 运行环境 / 语言 | 发现方式 | 数据传输通道 | 同步阻塞等待 |
| :--- | :--- | :--- | :--- | :--- |
| **Host** | C / C++ / C# / Python / Node.js (`@rapidlink/host`) | OS 文件锁宿主表 + 同端口 HTTP | WebSocket + Fast Track 共享内存 | 支持（`runtime_sync_*`） |
| **Host** | Emscripten WASM Worker（`@rapidlink/host/wasm`） | 主线程虚拟宿主表（`100001+`） | `SharedArrayBuffer` 多槽（自动降级 `postMessage`） | 宿主侧非阻塞轮询 |
| **Client** | Node.js & Electron（`@rapidlink/client`，内置 C++17 N-API 原生内核） | OS 文件锁宿主表（零网络探测）+ WASM 本地合并 | Fast Track 共享内存（自动回退 WS）+ WASM SAB | 支持（`sendSync` / `sendRequestSync`） |
| **Client** | 现代浏览器 / Web Worker（`@rapidlink/client` `browser`） | 从 `12500..12529` 的 HTTP 入口获取宿主表（可含更高端口）+ WASM 本地合并 | WebSocket + 同端口 HTTP 长轮询 + WASM SAB | 支持（原生宿主走 HTTP 长轮询 `sendSync`；Worker 内支持 SAB `sendSync`） |

---

## 性能实测概览

2026-12-30 在 Apple M4（10 核、16 GiB）、macOS 26.6.2 arm64 上，用独立 C++ Release Host 和 Node.js v24.22.1 Client 通过共享内存跨进程测试。以下为 64 B 载荷。Windows 和真实 CAD 仍需单独验证。

一次嵌套调用按 `Client → Host → Client → Host` 发起三次同步请求，逐层返回后计一次。P50 从最外层发起计到最终返回。**CPU 100% 表示占用一个逻辑核**，每列统计该进程的全部线程。

| 负载 | 每秒完成次数 | P50（µs） | Host CPU | Client CPU |
| --- | ---: | ---: | ---: | ---: |
| 单连接空闲 15 秒 | — | — | 0.0002% | 0.0040% |
| 普通同步，60 Hz | 60 | 114.625 | 1.66% | 1.74% |
| 嵌套同步，60 Hz | 60 | 230.375 | 2.30% | 2.42% |
| 嵌套同步，100 Hz | 100 | 194.041 | 3.55% | 3.33% |
| 嵌套同步，60 Hz 每批 20 次 | 1,200 | 16.750 | 4.35% | 5.48% |
| 嵌套同步，60 Hz 反调内等待约 1 ms | 60 | 1,521.875 | 5.17% | 2.73% |
| 普通同步满载 | 2,316,604 | 0.416 | 99.82% | 99.97% |
| 串行异步满载 | 996,400 | 0.917 | 99.11% | 107.71% |
| 嵌套同步满载 | 291,767 | 2.375 | 98.39% | 182.82% |

每批 20 次时，首条嵌套调用的 P50 为 207.416 µs，其余 19 条为 16.583 µs。评估偶发交互时应参考单次限频数据。持续同步满载时，Host 主线程的 16 ms 定时器在三轮 2.5 秒测试中从修复前的 2、3、0 次恢复至每轮 156 次。该指标只反映主循环获得的调度机会。

详见[完整基准与 CPU 数据](BENCHMARK.md)、[主线程响应与延迟回复](BENCHMARK.md#嵌套等待与主线程响应)和[逐轮采样 CSV](docs/benchmarks/2026-12-30.csv)。

---

## 目录结构

```text
rapidlink/
├── CMakeLists.txt                   # 顶层独立 CMake 聚合构建入口
├── BENCHMARK.md                     # 全栈性能基准测试报告
├── LICENSE                          # Apache-2.0 许可证
├── 3rdparty/                        # 仓库内置头文件依赖（asio, websocketpp, rapidjson, nanotime, utils）
├── common/                          # Host 与原生 Client 共用的内部 C++ 头文件（布局、宿主发现、协议字段）
├── envelope/                        # 32 字节定长二进制信封编解码库（C ABI + TypeScript，见 envelope/README.md）
├── host/                            # 宿主服务端运行时（C ABI v2 / C++ / C# / Python / Node N-API / WASM Worker，见 host/README.md）
└── client/                          # 客户端运行时（Node N-API C++17 原生加速内核 + TypeScript Node / Browser / WASM SDK，见 client/README.md）
```

---

## 独立编译与测试

### 1. 原生库与 C / C++ / Python 测试

顶层构建和单独构建 `host/` 或 `client/` 都会自动引入 [`RapidLink::Common`](common/README.md)。它只提供内部头文件，部署时无需额外的动态库。单独编译 `envelope/` 不依赖 `common/`。

顶层 `CMakeLists.txt` 提供如下构建选项：
- `RAPIDLINK_BUILD_HOST`（默认 `ON`）：构建 `RapidLink::Host` 动态库及 C/C++/Python/C# 测试
- `RAPIDLINK_BUILD_HOST_NODE`（默认 `OFF`）：构建 `@rapidlink/host` 的 Node-API 原生扩展 `runtime_node`
- `RAPIDLINK_BUILD_CLIENT_NODE`（默认 `OFF`）：构建 `@rapidlink/client` 的 Node-API 原生扩展 `node_native`
- `BUILD_TESTING`（默认 `ON`）：启用 CTest 单元测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

如需同时编译两个 Node-API 扩展（产物自动拷贝至对应 `typescript/prebuilds/`）：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DRAPIDLINK_BUILD_HOST_NODE=ON -DRAPIDLINK_BUILD_CLIENT_NODE=ON
cmake --build build --parallel
```

### 2. TypeScript 包构建与端到端测试

```bash
# 1. @rapidlink/envelope
npm --prefix envelope/typescript install
npm --prefix envelope/typescript test

# 2. @rapidlink/host（如需重建当前平台原生扩展，可执行对应 native:* 脚本，如 npm --prefix host/typescript run native:macos:arm64）
npm --prefix host/typescript install
npm --prefix host/typescript test

# 3. @rapidlink/client（如需重建当前平台原生扩展，可执行对应 native:* 脚本，如 npm --prefix client/typescript run native:macos:arm64）
npm --prefix client/typescript install
npm --prefix client/typescript test
```
