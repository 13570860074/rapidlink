# RapidLink

`RapidLink` 是一个**独立自包含、零业务序列化耦合**的跨语言、跨进程 / Web / WASM 高性能二进制信封通信运行时，专为桌面端 CAD / CAE / DCC 工业引擎、多进程微服务插件以及浏览器 / WebAssembly 协同应用设计。

---

## 核心特色（Why RapidLink）

### 1. 零业务 Schema 耦合的纯 32 字节定长信封
- **完全不透明载荷**：零 `rapidbuf` / FlatBuffers / Protobuf 绑定，业务 `payload` 视为纯二进制字节流，可自由承载任意序列化格式或原始几何/点云/图像缓冲区。
- **可演进版本前缀 + $O(1)$ 定长头**：所有帧固定前 4 字节为小端 `uint32` 协议版本号；`v1` 采用 **32 字节、8 字节对齐**小端信封头，支持 $O(1)$ 字段直读、零 `DataView` 纯位运算编解码及零对象分配热路径（`envelope_encode_header` / `writeEnvelopeHeader` / `readEnvelopePayload`）。
- **正交状态机**：`5` 类消息大类（`REQUEST` / `RESPONSE` / `STREAM` / `CANCEL` / `EVENT`）与 `3` 个正交控制位（`OPEN` / `END` / `EXPECT_REPLY`）统一覆盖单向通知、同步/异步 RPC、双向流式分帧、带参数过滤的事件订阅推送与精确取消；客户端奇数 ID 与宿主偶数 ID 物理隔离。
- **业务 `flag` 零占用**：`0xFFFF0000..0xFFFFFFFF` 保留给内部控制任务（按“一个任务一个类”声明于 `task-manager/core/` 与 `task/core/`，统一使用标准 UTF-8 JSON），`0x00000000..0xFFFEFFFF` 完整归还业务层。

### 2. 跨进程 / Web / WASM 三栖自适应透明加速
- **原生 64MB Fast Track 共享内存**：WebSocket 完成标准 JSON 控制握手后自动升级至每连接独占的 **128B 缓存行对齐双向双槽（`request` 1 MiB + `reply` 1 MiB）**共享内存通道（16B 载荷对齐）；采用 **Futex / Dekker 双态门控**，高频突发期双端用户态短窗自旋（**零系统调用**），空闲期落入内核信号量/Event 休眠（**0% 空闲 CPU**）；`<= 1 MiB` 走无锁散聚直写（`sendParts`）与 `DirectConsumed` 零中间拷贝快路径，`> 1 MiB` 自动按 1 MiB 阻塞分片与流式重组，单帧最高支持 **64 MiB**；异常或纯浏览器环境平滑回退 WebSocket。
- **WASM `SharedArrayBuffer` 多槽直通**：通过虚拟端口 `100001+` 与操作系统 TCP 端口物理隔离，支持 `1..32` 并发客户端多槽共享内存（Worker `Atomics.wait` 同步 `sendSync` + 主线程 `Atomics.waitAsync` 异步 `sendAsync`），无 COOP/COEP 跨源隔离环境自动降级为 `postMessage` 槽位桥。
- **双入口条件导出**：`@rapidlink/client` 通过 `"import"`（Node.js / Electron 原生加载器优先）与 `"browser"`（**零 `node:*` 引用**，同端口 HTTP 发现 + WebSocket + WASM SAB）暴露一致的 `ScriptRuntime` API。

### 3. 面向单主线程引擎的嵌套同步 RPC 与三模式派发
- **主线程安全嵌套同步等待**：原生支持同步阻塞 RPC（客户端 `sendSync` 与零对象分配热路径 `sendRequestSync`，宿主 `runtime_sync_task` / `runtime_sync_stream` / `runtime_sync_event`），等待期间允许对端反向嵌套发起同步请求，非目标帧安全重入或延迟排队，配合 `isInSyncWait()` / `isWaitingSync()` 状态保护杜绝互等死锁。
- **三种宿主事件循环派发模式**：
  - `PLATFORM`（默认）：自动接入原生主循环（Windows `HWND_MESSAGE` / macOS GCD 主队列）；
  - `EXTERNAL`：跨线程去重 `onWakeup` 通知 + 主线程 `runtime_poll()` 排空（适配 Node.js `uv_async_t`、游戏/CAD 渲染帧循环与单线程 WASM）；
  - `OWNED`：主线程调用 `runtime_run()` 阻塞运行，支持跨线程 `runtime_stop()` 优雅退出。

### 4. 零副作用多环境宿主发现与内核级崩溃自愈
- **循环端口探测 + 同端口 WS/HTTP 复用（`12500..12529`）**：单机最多支持 30 个并发原生宿主，第三方占口自动顺延；每个监听端口同时承载 WebSocket 与同端口 HTTP 服务（连接层仅抛出纯传输层 `onHttpMsg`，`FRuntimeHostService` 仅响应 `GET /.rapidlink/v1/hosts` 与 `/.rapidlink/v1/info` 并附带 `Access-Control-Allow-Private-Network: true`，其余 HTTP 路由开放给业务层自由扩展）。
- **OS 文件句柄存活锁宿主表（`3rdparty/utils/FHostRegistry.h`）**：
  - 锁文件路径按平台与用户隔离：Windows `%TEMP%\rapidlink\<domain>\hosts\<pid>-<port>.json`、Linux `$XDG_RUNTIME_DIR/rapidlink/<domain>/hosts/<pid>-<port>.json`、macOS/POSIX `<TMPDIR|/tmp>/rapidlink-<uid>/<domain>/hosts/<pid>-<port>.json`（可通过 `RAPIDLINK_RUNTIME_DIR` 覆盖）；
  - 原生进程通过 POSIX `flock` / Windows `LockFileEx` 实现微秒级零网络探测发现与宿主互发现 `listHosts()`，绝不触发控制台报错或宿主伪 `onOpen`；进程崩溃（如 `SIGKILL`）后由内核自动释锁，并在下次枚举时自动清扫残留文件。
- **多租户 `domain` 隔离与 256 KB 动态元数据**：支持按 `domain` 隔离宿主池，运行期通过 `setHostData` 实时更新 UTF-8 文本或任意二进制元数据（WASM Worker 宿主自动同步至主线程虚拟注册表）。

### 5. 纯 C ABI v1 跨编译器基石与五语言对称 SDK
- 动态库仅导出 **31 个纯 C 函数**（8 字节显式对齐结构体，零 STL / CRT 跨编译器耦合）；
- 提供 `host/loader/c` 与 `host/loader/cpp` 动态加载器，头文件严格兼容 **C99 与 C++98/03**（支持 VS2010+ 等老旧工业宿主按需加载）；
- 在 **C、C++、TypeScript/Node.js、C#（.NET）、Python（纯标准库 `ctypes`）** 五种宿主语言上提供严格对称的 `RuntimeHost` 面向对象接口。

### 6. 完全自包含、零外部仓库依赖
- `3rdparty/` 内置 `asio`、`websocketpp`、`rapidjson`、`nanotime` 与 `utils/FHostRegistry.h` 等全部头文件依赖，克隆即编。

---

## 协议架构与多端能力矩阵

### 32 字节 Envelope v1 包头与内部控制任务

| 偏移 | 字节 | 字段 | 类型 | 说明 |
| :--- | :--- | :--- | :--- | :--- |
| `0` | `4` | `version` | `uint32` | 协议版本号（v1 为 `1`） |
| `4` | `2` | `type` | `uint16` | 消息大类：`1=Request`, `2=Response`, `3=Stream`, `4=Cancel`, `5=Event` |
| `6` | `2` | `ctrl` | `uint16` | 正交控制位：`0x01=Open`, `0x02=End`, `0x04=ExpectReply` |
| `8` | `8` | `id` | `uint64` | 任务/流/事件唯一标识（客户端奇数、宿主偶数） |
| `16` | `8` | `seq` | `uint64` | 流/事件帧序号（普通请求为 `0`，回复原样带回） |
| `24` | `4` | `flag` | `uint32` | 业务标识（`0..0xFFFEFFFF` 归属业务层；`0xFFFF0000+` 内部保留） |
| `28` | `4` | `payloadLen` | `uint32` | 紧随包头的不透明业务载荷字节数 |

内部高保留段控制任务（标准 UTF-8 JSON 载荷）：`InitHost`（`0xFFFF0001`）、`InitClient`（`0xFFFF0002`）、`QueryHostInfo`（`0xFFFF0003`）、`CreateFastChannel`（`0xFFFF0005`）、`CloseFastChannel`（`0xFFFF0006`）。

### 多语言 / 多环境支持矩阵

| 角色 | 运行环境 / 语言 | 发现方式 | 数据传输通道 | 同步阻塞等待 |
| :--- | :--- | :--- | :--- | :--- |
| **Host** | C / C++ / C# / Python / Node.js (`@rapidlink/host`) | OS 文件锁宿主表 + 同端口 HTTP | WebSocket + 64MB Fast Track 共享内存 | 支持（`runtime_sync_*`） |
| **Host** | Emscripten WASM Worker（`@rapidlink/host/wasm`） | 主线程虚拟宿主表（`100001+`） | `SharedArrayBuffer` 多槽（自动降级 `postMessage`） | 宿主侧非阻塞轮询 |
| **Client** | C++17 / Node.js & Electron（`@rapidlink/client`） | OS 文件锁宿主表（零网络探测）+ WASM 本地合并 | 64MB Fast Track 共享内存（自动回退 WS）+ WASM SAB | 支持（`sendSync` / `sendRequestSync`） |
| **Client** | 现代浏览器 / Web Worker（`@rapidlink/client` `browser`） | 同端口 HTTP（`12500..12529`）+ WASM 本地合并 | 纯 WebSocket + WASM SAB | Worker 内支持 SAB `sendSync` |

---

## 性能实测概览

> 实测平台：Apple M4（10 核）/ 16 GiB / macOS 26.5.2 arm64 / Release（`-O3 -DNDEBUG`）/ Node.js v26.13.0 / Python 3.15.2。完整测试数据、方法论与剖析见 **[BENCHMARK.md](./BENCHMARK.md)**。

| 基准维度 | 测试项 | 实测结果 | 对比 / 说明 |
| :--- | :--- | :--- | :--- |
| **32B 信封编解码** | C++ `envelope_decode` / `encode_header` | **2.10~2.27 ns/op** / **2.81 ns/op** | $O(1)$ 零拷贝解码；64 KiB 复用编码 **71,732 MiB/s** |
| **32B 信封编解码** | TS `writeEnvelopeHeader` / `encodeEnvelope(reuse)` | **17.38 ns/op** / **68,488 MiB/s** (64 KiB) | 复用缓冲较新分配提速 **2.59x** |
| **跨进程 64MB 共享内存** | `sendRequestSync`（`64 B` Echo） | P50 **0.375 µs** / **2.48M QPS** | 相比同机 WebSocket（`29.83 µs`）延迟降低 **79.6x** |
| **跨进程 64MB 共享内存** | `1 MiB - 32 B` 双向 Echo / 单向上行 | **12,148 MiB/s** / **12,659 MiB/s** | 相比 WebSocket 串行提升 **16.1x**（16 并发仍高 **8.3x**） |
| **跨进程大包分片** | `32 MiB` Echo / `64 MiB - 64 B` 上行 | **1,218.6 MiB/s** / **1,244.0 MiB/s** | 跨槽 1 MiB 自动分片与流式重组 |
| **多语言 Host 对比** | `64 B` / `1 MiB - 32 B`（C++ · Node · Python） | P50 **0.42 · 1.25 · 3.42 µs** | `1 MiB` 吞吐 **11.9 · 8.8 · 7.4 GiB/s** |
| **WASM SAB Worker** | `64 B` `sendSync` / `1 MiB` `sendAsync` | P50 **2.667 µs** / **7,233.7 MiB/s** | 4 MiB 跨槽分片 **5,103.1 MiB/s** |
| **宿主发现与建连** | 文件锁发现（1 宿主） / 冷建连+SHM 升级 | P50 **26.58 µs** / **419.25 µs** | `SIGKILL` 死锁文件清扫均值 **98.76 µs** |

---

## 目录结构

```text
rapidlink/
├── CMakeLists.txt                   # 顶层独立 CMake 聚合构建入口
├── BENCHMARK.md                     # 全栈性能基准测试报告
├── LICENSE                          # Apache-2.0 许可证
├── 3rdparty/                        # 仓库内置头文件依赖（asio, websocketpp, rapidjson, nanotime, utils/FHostRegistry.h）
├── envelope/                        # 32 字节定长二进制信封编解码库（C ABI + TypeScript，见 envelope/README.md）
├── host/                            # 宿主服务端运行时（C ABI v1 / C++ / C# / Python / Node N-API / WASM Worker，见 host/README.md）
└── client/                          # 客户端运行时（C++17 核心 / Node N-API / TypeScript Node + Browser + WASM，见 client/README.md）
```

---

## 独立编译与测试

### 1. 原生库与 C / C++ / Python 测试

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
