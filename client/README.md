# RapidLink Client (`client/`)

`client/` 是 RapidLink 的跨平台客户端通信运行时模块，与同级 `envelope/`、`host/`、`3rdparty/` 完全自包含协同构建，零外部仓库与零 `rapidbuf` 依赖：

- `src/`：C++17 原生客户端连接引擎（`RuntimeHostService` 本地文件锁宿主表零探测读取、WebSocket 客户端、`task-manager/core/` 标准 JSON 控制任务握手、每连接独占 64MB Fast Track 共享内存加速通道、`sendSync` 主线程嵌套同步等待），其中 N-API 绑定代码严格隔离在 `src/node-binding/`；
- `typescript/`：TypeScript 客户端包（`@opencax/runtime-script`），通过 `"import"`（Node.js / Electron 原生加载器入口）与 `"browser"`（纯浏览器宿主同端口 HTTP 发现 + WebSocket + WASM `SharedArrayBuffer` 入口）条件导出统一跨端 API。

## 宿主发现与传输机制

1. **多环境零副作用宿主发现（`runHostApps` / `runHostAppsAsync`）**：
   - **Node.js / 原生进程**：通过 `3rdparty/utils/FHostRegistry.h` 直接扫描 `<temp>/rapidlink/<domain>/hosts/*.json` 并校验 OS 文件句柄存活锁，零网络端口探测，自动清扫异常崩溃进程遗留文件；
   - **浏览器 Web 前端**：通过宿主 `12500..12529` 同端口 HTTP 发现接口（`GET /.rapidlink/v1/hosts?domain=<domain>`）获取在线宿主列表（含 `hostData` 元数据），优先请求首端口 `12500`，若被第三方程序占用则自动从后续在线宿主同端口 HTTP 获取完整列表，全程绝不触发宿主侧伪 WebSocket 连接；
   - **WASM 同页虚拟宿主**：自动合并 `registerLocalHost` 注册的 `100001+` 虚拟端口宿主，并支持 Worker 侧动态更新 `domain` 与 `hostData`。
2. **透明 64MB Fast Track 共享内存加速**：
   - 原生客户端在 WebSocket 完成标准 JSON 控制握手后，自动通过 `CreateFastChannelTask`（`0xFFFF0005`）协商升级至每连接独占共享内存通道（单分片 `1 MiB`，最大重组 `64 MiB`），支持 `sendAsync` 异步请求与 `sendRequestSync` 零拷贝同步调用；超时或纯浏览器环境下自动走 WebSocket 通道。

## 独立构建与测试

```sh
cmake -S client -B client/build -DCMAKE_BUILD_TYPE=Release
cmake --build client/build --parallel
npm --prefix client/typescript test
```
