# RapidLink

`RapidLink` 是独立自包含、零业务序列化耦合的跨语言、跨进程 / Web / WASM 高性能信封通信运行时：

- **纯 32 字节定长信封（`envelope/`）+ 零 `rapidbuf` 依赖**：内部控制任务在 `task-manager/task.h` 与 `task-manager/core/`（TS 对应 `task/task.ts` 与 `task/core/`）中按**“一个任务一个类”**声明，载荷统一采用**标准 UTF-8 JSON**（高保留段 `0xFFFF0001..0xFFFF0006`），`0..0xFFFEFFFF` 完整归还业务层。
- **循环端口探测同端口 WebSocket + HTTP（`12500..12529`）+ 本地文件句柄锁宿主表（`3rdparty/utils/FHostRegistry.h`）**：
  - 每个原生 Host 循环探测 `12500..12529` 端口区间，选择首个未开启的端口同时承载 WebSocket 与对应 HTTP 服务（连接层仅抛出纯传输层 `onHttpMsg`，由 `FRuntimeHostService` 等业务服务按路由订阅处理）；
  - 在 `<temp>/rapidlink/<domain>/hosts/<pid>-<port>.json` 持有操作系统文件句柄存活锁（POSIX `flock` / Windows `LockFileEx`），进程崩溃由内核自动释放锁并在下次枚举时自动清理残留文件；
  - 支持多租户 `domain` 隔离、运行期动态更新 `setHostData`（UTF-8 或任意二进制字节，最大 256 KB）与宿主间相互发现 `listHosts()`；
  - 每条 WebSocket 同端口 HTTP 由 `FRuntimeHostService` 响应 `GET /.rapidlink/v1/hosts` 与 `/.rapidlink/v1/info`（附带 Private Network Access 预检响应头），其余 HTTP 路由保持开放供其他业务服务扩展，零伪造 WebSocket 连接。
- **每连接独占 64MB Fast Track 共享内存与 WASM `SharedArrayBuffer` 数据通道**：握手完成后原生进程间自动升级至独占环形共享内存通道，同页 / Worker WASM 宿主走 `100001+` 虚拟端口与 `SharedArrayBuffer` 多槽通道（自动同步 `domain` 与 `hostData`）。

## 目录结构

```text
rapidlink/
├── CMakeLists.txt                   # 顶层独立 CMake 聚合构建入口
├── 3rdparty/                        # 仓库内置头文件依赖（asio, websocketpp, nanotime, utils/FHostRegistry.h 等）
├── envelope/                        # 32 字节定长二进制信封编解码库（C ABI + TypeScript）
├── host/                            # 宿主服务端运行时（C ABI v1 / C++ / C# / Python / Node N-API / WASM Worker）
└── client/                          # 客户端运行时（C++17 核心 / Node N-API / TypeScript Node + Browser + WASM）
```

## 独立编译与测试

### 1. 原生库、N-API 扩展与 C/C++/Python 测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DRAPIDLINK_BUILD_NODE_ADDONS=ON -DRAPIDLINK_BUILD_TESTS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

### 2. TypeScript 包构建与端到端测试

```bash
cd envelope/typescript && npm run build && npm test
cd ../../host/typescript && npm install && npm test
cd ../../client/typescript && npm install && npm test
```
