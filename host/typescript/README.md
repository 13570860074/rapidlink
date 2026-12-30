# @rapidlink/host

`@rapidlink/host`（v1.0.0）将 RapidLink C++ `host/` 封装为 Node-API 原生扩展（`runtime_node`）与严格类型化的 TypeScript 接口，并通过 `@rapidlink/host/wasm` 子路径提供零 Node 依赖的 WebAssembly Host Worker `SharedArrayBuffer` 引导器。

**升级提示**　请同步更新 Host、Client、原生扩展和 `@rapidlink/envelope`。V1 握手无法区分重排前后的事件、取消和控制位编码。

## 能力概览

- **Node.js / Electron 原生宿主（`@rapidlink/host`）**：
  - 启动时读取在线宿主表，从 `12500` 开始跳过已注册端口，最多尝试监听 30 个候选端口。首个成功绑定的端口同时提供 WebSocket 和 HTTP 服务（含 `POST /.rapidlink/v1/wheel` 浏览器同步长轮询端点）。
  - 由 `FHostManager` 在平台隔离目录（Windows `%TEMP%\rapidlink\hosts\`、Linux `$XDG_RUNTIME_DIR/rapidlink/hosts/`、macOS/POSIX `<TMPDIR|/tmp>/rapidlink-<uid>/hosts/`，支持 `RAPIDLINK_RUNTIME_DIR` 覆盖）写入带 OS 文件句柄存活锁的 `<pid>-<port>.json` 宿主记录，并响应同端口 `GET /.rapidlink/v1/hosts` 与 `/.rapidlink/v1/info`（附带 `Access-Control-Allow-Private-Network: true`）；
  - 支持初始化携带 `hostType` 与 `metadata`（最大 `256 KB` 文本或二进制元数据）、查询自身运行信息 `hostInfo` 与宿主互发现 `listHosts`；
  - 支持与原生客户端自动协商升级至每连接独占 Fast Track 共享内存加速通道。
- **WASM Worker 宿主引导器（`@rapidlink/host/wasm`）**：
  - 纯 JS/TS 零 Node 原生依赖导出 `WASM_HOST_SAB_PROTOCOL` 与 `buildWasmHostWorkerScript(options)`，在 Worker 线程内桥接 Emscripten WASM 模块与 `SharedArrayBuffer` 多槽协议，并通过 `host-meta` 消息将 Worker 内更新的 `hostType` 与 `metadata` 实时同步回主线程虚拟宿主注册表。

## 调用顺序

`taskAsync`、`streamAsync` 和 `eventAsync` 在正常调度时可并发发送，允许逆序回复。同步等待、业务处理器或完成回调内提交的独立请求会在恢复正常调度后发送。`Promise.all` 仍按输入顺序返回结果。如果后一项依赖前一项完成，请逐项 `await`。

`taskSync`、`streamSync` 和 `eventSync` 自动标记同步等待，按嵌套顺序返回。双方支持时，等待中收到的独立异步请求会在恢复正常调度后派发。异步回复先匹配，完成回调也在正常调度时执行。同步反调需要在当前回调内直接回复。使用相同线格式但未声明 `syncFlag` 的对端沿用原有重入规则。调用方无需设置或复制 `Sync`。

宿主本地最多同时等待 64 层同步调用。第 65 层调用 `taskSync`、`streamSync` 或 `eventSync` 时会在发送前返回 `null`。已有调用可逐层返回，退栈后能继续使用同一连接。

断连后 `listClients()` 立即排除该连接。同步栈退出后，已匹配的异步回复和未完成请求的失败回调先于订阅结束和 `onClose` 派发。`clientInfo(clientId)` 在这些回调中仍有效，`onClose` 返回后才移除。使用 Promise 时，`then` 或 `await` 续体由 JS 调度，如需身份信息可提前保存快照。

## 使用示例

```ts
import { runtimeHost, RuntimeEnvelopeCtrl } from "@rapidlink/host";

runtimeHost.on({
    onTask: (clientId, envelope) => {
        if ((envelope.ctrl & RuntimeEnvelopeCtrl.ExpectReply) !== 0) {
            runtimeHost.reply({
                clientId,
                taskId: envelope.id,
                seq: envelope.seq,
                payload: new Uint8Array(0),
            });
        }
    },
});

runtimeHost.init({
    hostType: "my-node-host",
    metadata: JSON.stringify({ activeDoc: "assembly.step" }),
});
```

> 包内同时导出 `RuntimeHost` 类与默认单例 `runtimeHost`，与其他宿主语言的 `RuntimeHost` 接口保持对称。

## 构建与测试

```bash
npm install
npm run native:macos:arm64
npm test
npm run test:pack
```

请按平台选择对应的 `native:*` 脚本。Windows x64 使用 `npm run native:win:x64`，需要与 Node 版本匹配的头文件及 `x64/node.lib`。运行时首次加载会校验 ABI 2 和 Envelope 1，版本不符时需要重新构建对应的原生扩展。

`test:pack` 会生成 npm 压缩包，在仓库外离线安装，分别运行 NodeNext 和 Bundler 类型检查，并使用已安装的包执行通信测试。发布前会自动执行这项检查。测试只加载当前进程架构的扩展，发布多平台包时应在各目标平台分别验证。
