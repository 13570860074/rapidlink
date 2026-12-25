# RapidLink 性能基准测试报告

> **测试日期**：2026-12-24（本地基准运行时间戳 `2026-12-24T16:55:34Z`）  
> **目标版本**：`RapidLink v1.0.0`（Envelope v1 / Host ABI v1）

---

## 核心性能指标速览（Executive Summary）

- **32 字节定长信封编解码（`envelope/`）**：
  - C++ 原生 `RapidLink::EnvelopeStatic`：纯包头编码 `envelope_encode_header` 仅 **2.810 ns/op**（**355.9M ops/s**），字段直读 **1.529 ns/op**（**653.9M ops/s**），零拷贝解码 `envelope_decode` 恒定 **2.10 ~ 2.27 ns/op**（**440M ~ 476M ops/s**），64 KiB 载荷复用缓冲编码带宽达 **71,732.55 MiB/s**（~70.05 GiB/s）。
  - TypeScript `@rapidlink/envelope`：零对象分配写头 `writeEnvelopeHeader` **17.375 ns/op**（**57.55M ops/s**），零拷贝视图读载荷 `readEnvelopePayload` **37.669 ns/op**（**26.55M ops/s**），64 KiB 载荷启用 `reuseBuffer` 编码吞吐 **68,488.15 MiB/s**（较每次新分配 `Uint8Array` 提速 **2.59x**）。
- **跨进程 64MB Fast Track 共享内存 RPC（Node.js N-API Client ↔ C++ Native Host）**：
  - **亚微秒级往返延迟**：`sendRequestSync`（零对象分配热路径）在 `0 B` 与 `64 B` 载荷下的 **P50 RTT 分别为 0.333 µs 与 0.375 µs**（均值 `0.404 µs`，峰值 **2,475,931.5 QPS**）。
  - **>12 GiB/s 峰值有效载荷带宽**：在单槽 1 MiB 零分片满载上限（`1,048,544 B`）下，双向 Echo 往返总吞吐达 **12,148.29 MiB/s**（~11.86 GiB/s），单向上行极限带宽达 **12,659.28 MiB/s**（~12.36 GiB/s，平均 **78.991 µs**）。
  - **相比同机纯 WebSocket 通道**：`64 B` 小包 P50 延迟降低 **79.6x**（`0.375 µs` vs `29.834 µs`），QPS 提升 **81.4x**；`1 MiB - 32 B` 大包串行延迟降低 **17.0x**（`152.0 µs` vs `2,590.3 µs`），双向总吞吐高出 **16.1x**（对比 16 并发 WebSocket 流水线仍高出 **8.3x**）。
- **多语言宿主运行时（同一 Node.js 客户端 `sendRequestSync` 对接不同语言 Host 子进程）**：
  - `64 B` P50 RTT：C++ Native **0.416 µs**、Node.js N-API **1.250 µs**、Python `ctypes` **3.417 µs**；
  - `1 MiB - 32 B` 双向总吞吐：C++ **11,906.48 MiB/s**、Node.js **8,801.62 MiB/s**、Python **7,389.85 MiB/s**。
- **WASM `SharedArrayBuffer` 跨线程通道（`WasmSabHub` + Node `worker_threads`）**：
  - `64 B` 跨线程 `sendSync` P50 RTT **2.667 µs**（`sendAsync` **4.375 µs**），`1 MiB - 32 B` 双向吞吐 **7,148.53 MiB/s**；跨槽 4 MiB 分片重组 P50 仅 **1,559.292 µs**（`4,958.22 MiB/s`）。
- **零网络副作用本地宿主发现（`FHostRegistry`）**：
  - C++ 原生 `runtime_list_hosts`（1 / 4 / 8 台在线宿主）耗时 **21.55 µs / 62.49 µs / 107.27 µs**；Node.js `runHostAppsAsync` 枚举 1 台宿主 P50 **26.583 µs**（~36,211 ops/s），`SIGKILL` 崩溃残留锁文件自动清扫均值 **98.758 µs**；冷启动建连 + 标准 JSON 握手 + 64MB 共享内存升级全流程 P50 **419.25 µs**。

---

## 测试环境与方法论

### 软硬件环境

| 项目 | 规格 / 版本 |
| :--- | :--- |
| **处理器（CPU）** | Apple M4（10 核：4 性能核 + 6 能效核） |
| **内存（RAM）** | 16 GiB 统一内存（`17,179,869,184` bytes） |
| **操作系统** | macOS 26.5.2（Build `25F84`，`Darwin 25.5.0 arm64`） |
| **C/C++ 编译器** | AppleClang 21.0.0（`clang-2100.1.1.101`），构建参数 `-DCMAKE_BUILD_TYPE=Release` / `-std=c++17 -O3 -DNDEBUG` |
| **CMake** | `4.4.3` |
| **Node.js / V8** | `v26.13.0`（`V8 14.6.202.34-node.40`） |
| **Python** | `3.15.2`（`ctypes` 加载 `runtime_macos_arm64_v1.0.0.dylib`） |

### 统计口径与隔离说明

1. **隔离运行时目录**：所有测试均通过独立临时 `RAPIDLINK_RUNTIME_DIR` 运行，互不干扰且不污染系统环境。
2. **预热与防优化**：C++ 微基准采用 `std::chrono::steady_clock` 计时，`volatile uint64_t sink` 累加校验防止死代码消除；JS/Node.js 基准采用高精度 `performance.now()`，全部测试在正式采样前先执行充分预热（JIT 稳态与共享内存双端自旋窗激活）。
3. **吞吐量定义**：
   - **单向有效载荷带宽（`MiB/s`）**：$\text{PayloadBytes} \times \text{QPS} / 1024^2$（适用于单向上行、编码/解码、`STREAM`/`EVENT` 推送）。
   - **双向往返总有效载荷带宽（`Total MiB/s`）**：在 Echo 回显场景下，客户端发送 $N$ 字节并接收宿主回传 $N$ 字节，总有效载荷吞吐为 $2 \times \text{PayloadBytes} \times \text{QPS} / 1024^2$（不含 32 字节协议信封头开销）。

---

## 一、32 字节定长信封（`envelope/`）编解码性能

### 1.1 C++ 原生库（`RapidLink::EnvelopeStatic`）

基于 [envelope.cpp](file:///Users/liao/Project/rapidlink/envelope/src/envelope.cpp) 编译的静态库 `envelope_static_macos_arm64_v1.0.0.a`（`-O3 -DNDEBUG`）：

| 接口 / 操作 | 载荷大小 | 迭代次数 | 单次耗时 (ns/op) | 吞吐 (ops/s) | 有效带宽 (MiB/s) |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `envelope_encode_header`（32B 纯包头） | - | 10,000,000 | **2.810** | 355,916,749 | - |
| `envelope_payload_id` + `len`（O(1) 字段直读） | - | 10,000,000 | **1.529** | 653,909,973 | - |
| `envelope_decode`（校验 + 零拷贝指针借用） | 0 B | 5,000,000 | **2.101** | 475,852,485 | - |
| `envelope_decode` | 64 B | 5,000,000 | **2.228** | 448,750,817 | - |
| `envelope_decode` | 1 KiB | 5,000,000 | **2.272** | 440,144,061 | - |
| `envelope_decode` | 64 KiB | 5,000,000 | **2.211** | 452,256,748 | - |
| `envelope_decode` | 1 MiB | 5,000,000 | **2.221** | 450,311,827 | - |
| `envelope_encode`（复用预分配缓冲区） | 0 B | 5,000,000 | **3.095** | 323,067,852 | - |
| `envelope_encode`（复用预分配缓冲区） | 64 B | 5,000,000 | **4.198** | 238,195,428 | 14,538.30 |
| `envelope_encode`（复用预分配缓冲区） | 1 KiB | 2,000,000 | **17.052** | 58,644,720 | 57,270.23 |
| `envelope_encode`（复用预分配缓冲区） | 64 KiB | 200,000 | **871.292** | 1,147,721 | **71,732.55** |
| `envelope_encode`（复用预分配缓冲区） | 1 MiB | 20,000 | **14,547.133** | 68,742 | 68,742.07 |

> **关键观察**：`envelope_decode` 仅校验 32 字节小端定长头并借用原始缓冲区指针，时间复杂度严格为 $O(1)$（与载荷大小无关，恒定约 `2.2 ns`）。

### 1.2 TypeScript 包（`@rapidlink/envelope`）

基于 [envelope.ts](file:///Users/liao/Project/rapidlink/envelope/typescript/src/envelope.ts)（零 `DataView`、纯位运算读写）：

| 接口 / 操作 | 载荷大小 | 迭代次数 | 单次耗时 (ns/op) | 吞吐 (ops/s) | 带宽 (MiB/s) |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `writeEnvelopeHeader`（零对象分配写 32B 头） | - | 5,000,000 | **17.375** | 57,554,454 | - |
| `readEnvelopePayload`（零对象分配 `subarray` 视图） | - | 5,000,000 | **37.669** | 26,547,175 | - |
| `decodeEnvelope`（返回新对象 + `subarray` 视图） | - | 5,000,000 | **39.571** | 25,270,739 | - |
| `encodeEnvelope`（`reuseBuffer` / 新分配对比） | 0 B | 2,000,000 | 43.636 / 40.463 | 22.92M / 24.71M | - |
| `encodeEnvelope`（`reuseBuffer` / 新分配对比） | 64 B | 2,000,000 | **51.805** / 126.163 | **19.30M** / 7.93M | **1,178.18** / 483.78 |
| `encodeEnvelope`（`reuseBuffer` / 新分配对比） | 1 KiB | 1,000,000 | **58.536** / 204.860 | **17.08M** / 4.88M | **16,683.16** / 4,766.96 |
| `encodeEnvelope`（`reuseBuffer` / 新分配对比） | 64 KiB | 100,000 | **912.567** / 2,362.302 | **1.10M** / 0.42M | **68,488.15** / 26,457.24 |
| `encodeEnvelope`（`reuseBuffer` / 新分配对比） | 1 MiB | 10,000 | **14,732.583** / 31,919.200 | **67,877** / 31,329 | **67,876.76** / 31,329.11 |

---

## 二、多环境宿主发现、动态元数据与建连生命周期性能

### 2.1 本地文件句柄锁宿主表（`FHostRegistry`）

| 测试场景 | 环境 / 接口 | 规模 / 载荷 | P50 / 平均耗时 (µs) | P95 / P99 (µs) | 吞吐 (ops/s) |
| :--- | :--- | :--- | ---: | ---: | ---: |
| 宿主枚举（`flock` 存活探测） | C++ `runtime_list_hosts` | 1 台在线宿主 | 21.547 (avg) | - | 46,409.8 |
| 宿主枚举（`flock` 存活探测） | C++ `runtime_list_hosts` | 4 台在线宿主 | 62.490 (avg) | - | 16,002.5 |
| 宿主枚举（`flock` 存活探测） | C++ `runtime_list_hosts` | 8 台在线宿主 | 107.266 (avg) | - | 9,322.6 |
| 宿主枚举（跨 N-API JSON 解析） | Node `runHostAppsAsync` | 1 台在线宿主 | **26.583** / 27.616 | 31.750 / 45.958 | 36,211.2 |
| 宿主枚举（跨 N-API JSON 解析） | Node `runHostAppsAsync` | 4 台在线宿主 | **68.708** / 70.159 | 75.667 / 93.875 | 14,253.3 |
| 崩溃僵尸文件自动清扫 | Node `runHostAppsAsync`（`SIGKILL` 后） | 1 活 + 1 死文件 | **98.041** / 98.758 | 124.709 / 124.709 | 10,125.7 |
| 动态更新二进制元数据 | C++ `runtime_set_host_data` | 64 B | 2.663 (avg) | - | 375,451.8 |
| 动态更新二进制元数据 | C++ `runtime_set_host_data` | 4 KiB | 37.002 (avg) | - | 27,025.4 |
| 动态更新二进制元数据 | C++ `runtime_set_host_data` | 64 KiB | 552.783 (avg) | - | 1,809.0 |
| 动态更新二进制元数据 | C++ `runtime_set_host_data` | 256 KiB（上限） | 2,205.640 (avg) | - | 453.4 |

### 2.2 浏览器同端口 HTTP 发现、WASM 虚拟宿主表与建连升级

| 测试场景 | 细节 | 迭代次数 | Min (µs) | P50 (µs) | P95 (µs) | P99 (µs) | Avg (µs) | 吞吐 (ops/s) |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **浏览器同端口 HTTP 发现** | 首端口 `12500` 直接命中（1 次 `GET /.rapidlink/v1/hosts`） | 100 | 200.875 | **273.250** | 498.458 | 555.125 | 287.870 | 3,473.8 |
| **浏览器端口占用并发回退** | `12500` 被第三方占住，并发探测 `12501..12529` 命中 `12501` | 50 | 1,641.500 | **2,108.583** | 4,286.875 | 4,384.334 | 2,358.238 | 424.0 |
| **WASM 本地虚拟宿主发现** | `registerLocalHost` + `runHostAppsAsync`（`100001+`） | 10,000 | 2.125 | **2.333** | 2.791 | 3.000 | 2.439 | 409,968.9 |
| **WASM 动态更新 `hostData`** | `reg.setHostData(64B)` | 50,000 | 0.000 | **0.042** | 0.084 | 0.125 | 0.056 | 17,968,289.6 |
| **冷启动建连 + Fast Track 升级** | TCP/WS 建连 + JSON 握手 + 64MB POSIX SHM 映射打开 | 30 | 379.417 | **419.250** | 524.792 | 568.250 | 435.681 | 2,295.3 |

> 即使首端口 `12500` 被第三方应用占用，浏览器并发回退探测整个 `12501..12529` 端口段并拿到在线宿主表的中位耗时也仅 **2.11 ms**；正常首端口命中时仅需 **0.27 ms**，且全程零伪 WebSocket 连接、零宿主侧 `onOpen` 误触发。

---

## 三、跨进程端到端 RPC 延迟与吞吐（64MB Fast Track 共享内存 vs WebSocket）

### 3.1 `sendRequestSync`（零对象分配热路径）全载荷 Echo 矩阵

测试链路：Node.js N-API Client（[task.manager.ts](file:///Users/liao/Project/rapidlink/client/typescript/src/task/task.manager.ts) `sendRequestSync`）↔ C++ `cpp_echo_host`（`RUNTIME_DISPATCH_OWNED` + `runtime_reply` 零拷贝散聚直写）。

| 载荷大小 | 迭代次数 | Min (µs) | P50 (µs) | P95 (µs) | P99 (µs) | Avg (µs) | QPS (ops/s) | 单向有效带宽 (MiB/s) | 双向总吞吐 (MiB/s) |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **0 B** | 20,000 | 0.250 | **0.333** | 3.875 | 4.542 | 0.618 | 1,618,022.6 | - | - |
| **64 B** | 20,000 | 0.291 | **0.375** | 0.458 | 0.916 | 0.404 | **2,475,931.5** | 151.12 | 302.24 |
| **1 KiB** | 20,000 | 0.500 | **0.625** | 4.792 | 8.042 | 1.086 | 920,647.0 | 899.07 | 1,798.14 |
| **16 KiB** | 10,000 | 1.667 | **2.708** | 11.375 | 21.541 | 4.928 | 202,937.5 | 3,170.90 | 6,341.80 |
| **64 KiB** | 5,000 | 12.416 | **19.375** | 34.125 | 77.875 | 23.034 | 43,413.2 | 2,713.32 | 5,426.65 |
| **256 KiB** | 2,000 | 38.041 | **45.792** | 83.083 | 209.084 | 55.100 | 18,148.8 | 4,537.20 | 9,074.39 |
| **1 MiB - 32 B**（单槽上限） | 1,000 | 138.333 | **152.000** | 228.459 | 338.500 | 164.627 | 6,074.3 | 6,074.15 | **12,148.29** |
| **4 MiB**（跨槽分片） | 200 | 4,903.542 | **7,449.250** | 9,303.333 | 10,565.000 | 7,307.090 | 136.9 | 547.41 | 1,094.83 |
| **16 MiB**（跨槽分片） | 80 | 22,072.833 | **27,361.708** | 32,764.958 | 34,039.084 | 27,411.802 | 36.5 | 583.69 | 1,167.38 |
| **32 MiB**（跨槽分片） | 40 | 46,635.625 | **51,843.333** | 60,631.083 | 61,553.750 | 52,518.268 | 19.0 | 609.31 | 1,218.62 |

### 3.2 单向上行大包极限吞吐（4 字节 ACK）

| 载荷大小 | 迭代次数 | Min (µs) | P50 (µs) | P95 (µs) | Avg (µs) | QPS (ops/s) | 单向上行带宽 (MiB/s) |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **1 MiB - 32 B** (`1,048,544 B`) | 1,000 | 64.250 | **72.875** | 107.917 | 78.991 | 12,659.7 | **12,659.28** |
| **16 MiB** (`16,777,216 B`) | 100 | 10,265.875 | **13,589.584** | 15,800.084 | 13,206.240 | 75.7 | 1,211.55 |
| **64 MiB - 64 B** (`67,108,800 B`) | 30 | 42,792.791 | **52,765.042** | 54,782.167 | 51,448.495 | 19.4 | **1,243.96** |

> **单槽 vs 跨槽边界解析**：底层共享内存单槽容量 `kChunkCapacity` 为 `1 MiB`（`1,048,576 B`），减去 32 B 信封头后，单帧最大 **1,048,544 B** 可走无锁直写 + `DirectConsumed` 零中间拷贝快路径，带宽高达 **12.36 GiB/s**；超过 `1 MiB` 后触发按 1 MiB 切分 + `std::vector` 流式重组与 `sched_yield` / `nanotime_sleep` 槽位流控，吞吐稳定在 **1.1 ~ 1.24 GiB/s**。

### 3.3 客户端调用原语对比（Fast Track 共享内存）

| 载荷大小 | 调用原语 | P50 (µs) | P99 (µs) | Avg (µs) | QPS (ops/s) | 双向总吞吐 (MiB/s) |
| ---: | :--- | ---: | ---: | ---: | ---: | ---: |
| **64 B** | `sendRequestSync`（零分配同步） | **0.375** | 0.500 | 0.409 | **2,446,115.7** | 298.60 |
| **64 B** | `sendSync`（构造 `IEnvelope`） | 0.542 | 1.000 | 0.617 | 1,621,161.7 | 197.90 |
| **64 B** | `sendAsync`（串行 `c=1`） | 1.250 | 18.875 | 2.159 | 463,136.2 | 56.54 |
| **64 B** | `sendAsync`（流水线 `c=16`） | - | - | 1.056 | 946,861.3 | 115.58 |
| **64 B** | `sendAsync`（流水线 `c=64`） | - | - | 1.178 | 848,569.3 | 103.59 |
| **1 KiB** | `sendRequestSync` | **0.625** | 0.833 | 0.659 | **1,517,016.3** | 2,962.92 |
| **1 KiB** | `sendSync` | 0.833 | 9.250 | 2.972 | 336,498.8 | 657.22 |
| **1 KiB** | `sendAsync`（串行 `c=1`） | 1.416 | 10.875 | 2.556 | 391,288.2 | 764.23 |
| **1 KiB** | `sendAsync`（流水线 `c=16`） | - | - | 1.090 | 917,199.8 | 1,791.41 |
| **1 KiB** | `sendAsync`（流水线 `c=64`） | - | - | 1.310 | 763,198.6 | 1,490.62 |
| **64 KiB** | `sendRequestSync` | **19.083** | 68.709 | 22.334 | 44,774.9 | 5,596.86 |
| **64 KiB** | `sendSync` | 34.583 | 101.958 | 38.108 | 26,241.3 | 3,280.16 |
| **64 KiB** | `sendAsync`（串行 `c=1`） | 21.166 | 96.375 | 24.871 | 40,207.3 | 5,025.92 |
| **64 KiB** | `sendAsync`（流水线 `c=16`） | - | - | 13.462 | **74,281.5** | **9,285.18** |
| **64 KiB** | `sendAsync`（流水线 `c=64`） | - | - | 16.220 | 61,653.0 | 7,706.62 |

### 3.4 纯 WebSocket 通道实测 & Fast Track 共享内存加速比对比

纯 WebSocket 使用 `client/typescript/dist/browser.js` 连接同一 `cpp_echo_host` 同端口 WebSocket 服务（`websocketpp` 默认单帧上限 `32,000,000 B`，故测试范围覆盖 `0 B .. 16 MiB`）：

| 载荷大小 | WS 串行 P50 (µs) | WS 串行 QPS | WS 串行总吞吐 (MiB/s) | WS 16 并发总吞吐 (MiB/s) | SHM 串行 P50 (µs) | **P50 延迟加速比 (WS / SHM)** | **吞吐提升 (SHM vs WS 串行 / 16 并发)** |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **0 B** | 32.750 | 28,259.1 | - | - | 0.333 | **98.3x** | - |
| **64 B** | 29.834 | 30,415.1 | 3.71 | 22.39 | 0.375 | **79.6x** | **81.5x** / **13.5x** |
| **1 KiB** | 30.417 | 31,290.0 | 61.11 | 258.45 | 0.625 | **48.7x** | **29.4x** / **7.0x** |
| **16 KiB** | 73.625 | 13,163.0 | 411.34 | 1,023.75 | 2.708 | **27.2x** | **15.4x** / **6.2x** |
| **64 KiB** | 198.125 | 4,355.1 | 544.38 | 1,363.46 | 19.375 | **10.2x** | **10.0x** / **4.0x** |
| **256 KiB** | 685.459 | 1,415.1 | 707.54 | 1,443.89 | 45.792 | **15.0x** | **12.8x** / **6.3x** |
| **1 MiB - 32 B** | 2,590.333 | 378.1 | 756.16 | 1,461.93 | 152.000 | **17.0x** | **16.1x** / **8.3x** |
| **4 MiB** | 11,693.542 | 84.3 | 674.09 | 1,440.18 | 7,449.250 | **1.57x** | **1.62x** / 0.76x |
| **16 MiB** | 42,835.916 | 23.2 | 743.45 | 945.97 | 27,361.708 | **1.57x** | **1.57x** / 1.23x |

---

## 四、多语言宿主运行时横向对比（C++ vs Node.js N-API vs Python `ctypes`）

使用同一 Node.js N-API 客户端 `sendRequestSync` 对接三种语言的独立子进程宿主（均运行在 64MB Fast Track 共享内存通道上）：

| 载荷大小 | 宿主语言 & 派发模式 | Min (µs) | P50 (µs) | P95 (µs) | P99 (µs) | Avg (µs) | QPS (ops/s) | 双向总吞吐 (MiB/s) |
| ---: | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **64 B** | **C++ Native**（`OWNED`） | 0.333 | **0.416** | 1.250 | 7.042 | 0.733 | **1,364,305.2** | 166.54 |
| **64 B** | **Node.js N-API**（`EXTERNAL` + `uv_async_t`） | 1.125 | **1.250** | 1.459 | 3.042 | 1.454 | 687,564.2 | 83.93 |
| **64 B** | **Python `ctypes`**（`OWNED`） | 3.250 | **3.417** | 3.625 | 5.125 | 3.860 | 259,089.2 | 31.63 |
| **4 KiB** | **C++ Native**（`OWNED`） | 1.041 | **1.250** | 2.250 | 4.958 | 1.596 | **626,373.7** | 4,893.54 |
| **4 KiB** | **Node.js N-API**（`EXTERNAL`） | 1.875 | **2.125** | 6.917 | 9.458 | 3.002 | 333,163.6 | 2,602.84 |
| **4 KiB** | **Python `ctypes`**（`OWNED`） | 4.208 | **4.625** | 5.584 | 11.125 | 5.029 | 198,851.1 | 1,553.52 |
| **1 MiB - 32 B** | **C++ Native**（`OWNED`） | 139.666 | **153.250** | 262.041 | 313.833 | 167.971 | **5,953.4** | **11,906.48** |
| **1 MiB - 32 B** | **Node.js N-API**（`EXTERNAL`） | 182.417 | **202.542** | 354.625 | 606.041 | 227.224 | 4,400.9 | 8,801.62 |
| **1 MiB - 32 B** | **Python `ctypes`**（`OWNED`） | 214.583 | **267.917** | 333.500 | 549.750 | 270.633 | 3,695.0 | 7,389.85 |

> **跨语言开销剖析**：C++ Host 在 `onTask` 中可直接传递 `envelope->payload` 指针至 `runtime_reply` 实现零堆分配散聚发送；Node.js Host 需跨越 N-API 创建/拷贝 V8 `Uint8Array`（小包固定增加 ~`0.8 µs`）；Python `ctypes` Host 需构造 `bytes`、`Envelope` dataclass 与 `from_buffer_copy`（小包固定增加 ~`3.0 µs`），即便如此在 `1 MiB` 载荷下 Python 仍可达到 **7.22 GiB/s** 双向总吞吐。

---

## 五、WASM `SharedArrayBuffer` 跨线程通道与 `STREAM` / `EVENT` 连续推送

### 5.1 WASM `SharedArrayBuffer` 多槽通道（`WasmSabHub` + `worker_threads`）

在允许 `Atomics.wait` 的 `worker_threads` 环境（对应浏览器 Web Worker 运行模式）下测试跨线程 Echo：

| 载荷大小 | 模式 | Min (µs) | P50 (µs) | P95 (µs) | P99 (µs) | Avg (µs) | QPS (ops/s) | 双向总吞吐 (MiB/s) |
| ---: | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **64 B** | `sendSync`（Dekker `Atomics.wait`） | 1.375 | **2.667** | 7.583 | 26.625 | 3.931 | **254,403.8** | 31.06 |
| **64 B** | `sendAsync`（`Atomics.waitAsync`） | 2.750 | **4.375** | 14.750 | 28.791 | 7.094 | 140,971.4 | 17.21 |
| **1 KiB** | `sendSync` | 1.666 | **2.917** | 11.083 | 25.250 | 4.608 | **216,995.6** | 423.82 |
| **1 KiB** | `sendAsync` | 3.625 | **4.334** | 21.208 | 41.208 | 7.726 | 129,431.7 | 252.80 |
| **64 KiB** | `sendSync` | 19.916 | **27.542** | 52.875 | 97.333 | 33.729 | 29,648.0 | 3,706.00 |
| **64 KiB** | `sendAsync` | 21.417 | **28.584** | 44.667 | 108.333 | 32.660 | **30,618.4** | 3,827.30 |
| **256 KiB** | `sendSync` | 63.166 | **83.167** | 135.500 | 295.000 | 97.346 | 10,272.7 | 5,136.33 |
| **256 KiB** | `sendAsync` | 67.500 | **81.042** | 152.750 | 388.500 | 91.429 | **10,937.5** | 5,468.73 |
| **1 MiB - 32 B** | `sendSync` | 221.667 | **255.042** | 393.250 | 632.125 | 279.769 | 3,574.4 | 7,148.53 |
| **1 MiB - 32 B** | `sendAsync` | 229.625 | **254.709** | 379.750 | 834.500 | 276.476 | **3,617.0** | **7,233.69** |
| **4 MiB**（跨槽分片） | `sendSync` | 1,246.083 | **1,559.292** | 2,211.959 | 2,442.750 | 1,613.482 | 619.8 | 4,958.22 |
| **4 MiB**（跨槽分片） | `sendAsync` | 1,252.917 | **1,333.833** | 2,307.583 | 2,619.041 | 1,567.677 | **637.9** | **5,103.09** |

另测单线程 `WasmSabChannel.pump()` 槽位拆包交付基线：`64 B` 单次 P50 **0.250 µs**（**3,853,448 frames/s**），`64 KiB` 单次 P50 **5.917 µs**（**9,487.35 MiB/s**）。

### 5.2 `STREAM` 连续流帧与 `EVENT` 订阅广播突发吞吐（64MB Fast Track 共享内存）

| 传输语义 | 帧数 × 单帧载荷 | 总有效载荷 | 总耗时 (ms) | 吞吐帧率 (frames/s 或 events/s) | 有效带宽 (MiB/s) |
| :--- | :--- | ---: | ---: | ---: | ---: |
| `STREAM`（`OPEN` → `FRAME` → `END`） | `10,000 × 64 B` | 625.0 KiB | **5.34** | **1,873,989.9** | 114.38 |
| `STREAM`（`OPEN` → `FRAME` → `END`） | `200 × 64 KiB` | 12.5 MiB | 516.26 | 387.4 | 24.21 |
| `EVENT`（`OPEN` 订阅 → 连续推送） | `10,000 × 64 B` | 625.0 KiB | 10,460.97 | 955.9 | 0.06 |
| `EVENT`（`OPEN` 订阅 → 连续推送） | `800 × 16 KiB` | 12.5 MiB | **9.08** | **88,073.8** | **1,376.15** |

> **说明**：在宿主单次 `onTask` 回调中同步连续调用数百/上万次 `runtime_stream` / `runtime_event` 时，`FSharedMemoryTransport` 采用 **单槽直写 + 16 MiB 非阻塞 FIFO 待发队列**（`kMaxPendingBytes = 16 MiB`），每次仅在 `poll()` 轮询时从待发队列刷出一帧。一旦突发速率超过客户端消费速率导致入队积压，后续帧需等待定时/唤醒 `poll()` 逐帧排空；而在 `64 B` `STREAM`（5.34 ms / 1.87M frames/s）及 `16 KiB` `EVENT`（9.08 ms / 1.38 GiB/s）保持节奏均衡的消费窗口内，可实现近两百万帧/秒与超 GiB/s 级推送。

---

## 六、架构性能机制剖析与复现指引

### 6.1 实测数据背后的关键架构设计

1. **128 字节缓存行隔离与 16 字节载荷对齐（[posix-shared-memory-server.cpp](file:///Users/liao/Project/rapidlink/host/src/connect-manager/shared-memory/posix-shared-memory-server.cpp)）**：
   `request`、`reply` 槽位及 `requestWaiting` / `replyWaiting` 双侧休眠门控各自独占 128 B 缓存行（匹配 Apple Silicon 128 B Cache Line），彻底消除多核并发访问时的伪共享（False Sharing）；`FChunkSlot::data` 16 字节对齐，使 32 字节信封头后的业务载荷同样保持 16 B 对齐，利于 `memcpy` SIMD 矢量化。
2. **Futex / Dekker 双态门控与突发续期自旋（[host-fast-channel.cpp](file:///Users/liao/Project/rapidlink/host/src/connect-manager/host-fast-channel/host-fast-channel.cpp)）**：
   在连续突发请求期间，服务端与客户端均清零 `Waiting` 门控位并保持微秒级短窗口自旋探测，期间**完全零内核系统调用**（解释了 `64 B` 跨进程 RTT 低至 `0.375 µs` 的原因）；突发窗口结束后通过 `SEQ_CST` 全屏障 Dekker 复查再挂起至 `sem_wait`，实现 **空闲 0% CPU 占用**。
3. **零对象分配热路径（`sendRequestSync` + `sendParts` + `DirectConsumed`）**：
   客户端 `sendRequestSync` 复用固定 `m_sendBuffer` 与 `m_syncReplyBuffer`，配合 `writeEnvelopeHeader` 和 `readEnvelopePayload` 返回零拷贝视图，N-API 同步返回直接把共享内存槽位字节 `memcpy` 进 `replyBuf`，跳过中间 `std::vector` 堆分配与 V8 GC 压力。
4. **单槽 1 MiB 边界与跨槽流式分片**：
   `<= 1,048,544 B`（1 MiB - 32 B）消息单次即可写入 1 MiB 槽位，延迟仅百微秒级、带宽突破 **12 GiB/s**；`> 1 MiB` 消息自动切分并由对端流式重组（支持最高 **64 MiB** 单帧），受单槽乒乓同步往返与流式缓存重分配影响，带宽维持在 **1.1 ~ 1.24 GiB/s**（WASM SAB 跨线程 4 MiB 分片因同进程零内核映射拷贝开销，可达 **4.96 ~ 5.10 GiB/s**）。

### 6.2 复现构建与运行步骤

```bash
# 1. 构建 Release 原生库并运行基础单元测试
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
  -DRAPIDLINK_BUILD_HOST=ON -DRAPIDLINK_BUILD_HOST_NODE=OFF -DRAPIDLINK_BUILD_CLIENT_NODE=OFF
cmake --build build --parallel
ctest --test-dir build --output-on-failure

# 2. 编译并运行 C++ 原生微基准与测试宿主（假设 benchmark 源码位于 build/bench/）
clang++ -std=c++17 -O3 -DNDEBUG -Ienvelope/include -Ihost/include -I3rdparty/utils \
  build/bench/cpp_microbench.cpp build/envelope/envelope_static_macos_arm64_v1.0.0.a \
  build/host/runtime_macos_arm64_v1.0.0.dylib -Wl,-rpath,@executable_path/../host \
  -o build/bench/cpp_microbench
clang++ -std=c++17 -O3 -DNDEBUG -Ienvelope/include -Ihost/include \
  build/bench/cpp_echo_host.cpp build/host/runtime_macos_arm64_v1.0.0.dylib \
  -Wl,-rpath,@executable_path/../host -o build/bench/cpp_echo_host
./build/bench/cpp_microbench

# 3. 运行全链路跨语言/跨传输层基准套件
node build/bench/run_all_benchmarks.mjs
```
