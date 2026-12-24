# @opencax/runtime-host

`@opencax/runtime-host`（v1.0.0）将 RapidLink C++ `host/` 封装为 Node-API 原生扩展（`runtime_node`）与严格类型化的 TypeScript 接口，并通过 `@opencax/runtime-host/wasm` 子路径提供零 Node 依赖的 WebAssembly Host Worker `SharedArrayBuffer` 引导器。

## 能力概览

- **Node.js / Electron 原生宿主（`@opencax/runtime-host`）**：
  - 循环探测 `12500..12529` 端口区间并绑定首个未开启端口，每条 WebSocket 同端口承载 HTTP 服务；
  - 由 `FRuntimeHostService` 在 `<temp>/rapidlink/<domain>/hosts/<pid>-<port>.json` 写入带 OS 文件句柄存活锁的宿主记录，并响应同端口 `GET /.rapidlink/v1/hosts` 与 `/.rapidlink/v1/info`（附带 `Access-Control-Allow-Private-Network: true`）；
  - 支持 `setDomain`、`setHostData`（最大 `256 KB` 动态文本或二进制元数据）、`boundPort` 与宿主互发现 `listHosts`；
  - 支持与原生客户端自动协商升级至每连接独占 64MB Fast Track 共享内存加速通道。
- **WASM Worker 宿主引导器（`@opencax/runtime-host/wasm`）**：
  - 纯 JS/TS 零 Node 原生依赖导出 `WASM_HOST_SAB_PROTOCOL` 与 `buildWasmHostWorkerScript(options)`，在 Worker 线程内桥接 Emscripten WASM 模块与 `SharedArrayBuffer` 多槽协议，并通过 `host-meta` 消息将 Worker 内更新的 `domain` 与 `hostData` 实时同步回主线程虚拟宿主注册表。

## 使用示例

```ts
import { runtime, RuntimeEnvelopeCtrl } from "@opencax/runtime-host";

runtime.on({
    onTask: (clientId, envelope) => {
        if ((envelope.ctrl & RuntimeEnvelopeCtrl.ExpectReply) !== 0) {
            runtime.reply({
                clientId,
                taskId: envelope.id,
                seq: envelope.seq,
                payload: new Uint8Array(0),
            });
        }
    },
});

runtime.init({
    hostType: "my-node-host",
    domain: "default",
    hostData: JSON.stringify({ activeDoc: "assembly.step" }),
});
```

## 构建与测试

```bash
npm run native:macos:arm64
npm run native:macos:x64
npm test
```
