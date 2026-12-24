# @opencax/runtime-script

`@opencax/runtime-script` 是 RapidLink 客户端侧的纯信封（`IEnvelope`）跨环境传输与宿主发现运行时，**仅依赖同仓库 `@opencax/envelope`，零 `rapidbuf` 依赖**。

## 双入口条件导出

- **Node.js / Electron 入口（`"import"` -> `./dist/index.js`）**：自动按平台架构加载 `prebuilds/node_native_<platform>_<arch>_v1.0.0.node`（直接通过本地 OS 文件锁宿主表零网络探测发现本机在线宿主、自动升级每连接独占 64MB Fast Track 共享内存通道、支持原生 `sendSync` / `sendRequestSync` 同步 RPC），若原生扩展不可用则平滑回退宿主同端口 HTTP 发现 + WebSocket。
- **浏览器入口（`"browser"` -> `./dist/browser.js`）**：**零 `node:*` 模块引用**，通过宿主 `12500..12529` 同端口 HTTP 发现接口（`GET /.rapidlink/v1/hosts?domain=<domain>`）发现本机在线宿主表（零伪 WebSocket 连接），并通过 `WasmSabHub` / `WasmSabChannel`（`SharedArrayBuffer` + `Atomics.wait`）支持同页 Worker 内 WASM 宿主（虚拟端口 `100001+`，实时同步 `domain` 与 `hostData`）的同步/异步零拷贝通信。

## 核心导出

- `ScriptRuntime` / `scriptRuntime` / `ScriptRuntimeApplication`：按 `domain` 隔离的在线宿主发现（`runHostAppsAsync`）、通道绑定（`connectChannelAsync`）与纯 `IEnvelope` 异步/同步通信（`send` / `sendAsync` / `sendSync` / `sendRequestSync` / `sendAuto`）；
- `CONTROL_FLAGS` / `HOST_PORT_START` / `HOST_PORT_END` / `HOST_PORT_COUNT` / `normalizeDomain` / `encodeHostWireInfo` / `parseHostWireInfo`；
- `WASM_SAB_PROTOCOL` / `WasmSabHub` / `WasmSabChannel` / `registerLocalHost` / `unregisterLocalHost` / `listLocalHosts` / `updateLocalHostMeta`。

## 构建与测试

```bash
npm run build
npm test
```
