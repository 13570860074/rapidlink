[English](./README.md) | 简体中文

# @rapidlink/host

`@rapidlink/host`（v1.0.0）将 RapidLink C++ `host/` 封装为 Node-API 原生扩展（`runtime_node`）与严格类型化的 TypeScript 接口，并通过 `@rapidlink/host/wasm` 子路径提供零 Node 依赖的 WebAssembly Host Worker `SharedArrayBuffer` 引导器。

宿主仅支持 Envelope v1。运行时负责读写 48 字节定长包头，业务回调通过 `IRuntimeEnvelope` 接收消息。

npm 包内置 Windows ARM64 原生扩展。在 Windows ARM 设备上，ARM64 版 Node.js 或 Electron 加载 ARM64 扩展，x64 进程加载 x64 扩展。

## 业务消息

`IRuntimeEnvelope` 只交付 `type`、`ctrl`、`id`、`seq`、`flag` 和 `payload`。事件订阅快照还包含 `clientId`。从 `runtimeHost.envelopeVersion()` 或 `runtimeHost.clientInfo(clientId)?.envelopeProtoVersion` 查询协议版本。用 `RuntimeEnvelopeCtrl.ExpectReply` 判断是否需要回复，用 `runtimeHost.isInSyncWait()` 判断本次反调是否必须在返回前完成。运行时负责传递同步标志和调用链。

只有打开流时（`type: RuntimeStreamType.Open`）可以省略 `taskId`。后续数据帧和结束帧都使用已有的流 ID。`onTaskId` 仅用于 `taskAsync`，收到 ID 后可以调用 `cancel`。

`onEvent` 按位检查 `ctrl`。含 `RuntimeEnvelopeCtrl.Open` 时登记或更新订阅，含 `RuntimeEnvelopeCtrl.End` 时退订或通知断连，其余为触发。若含 `ExpectReply`，用收到的 `id` 和 `seq` 回复。客户端触发或退订时，省略 `flag` 或传入 `0` 会沿用同一连接上对应订阅的值。非零值只对当前帧生效。

## 能力概览

- **Node.js / Electron 原生宿主（`@rapidlink/host`）**：
  - 启动时读取在线宿主表，从 `12500` 开始跳过已注册端口，最多尝试监听 30 个候选端口。首个成功绑定的端口同时提供 WebSocket 和 HTTP 服务（含 `POST /.rapidlink/v1/wheel` 浏览器同步长轮询端点）。
  - 由 `FHostManager` 在平台隔离目录（Windows `%TEMP%\rapidlink\hosts\`、Linux `$XDG_RUNTIME_DIR/rapidlink/hosts/`、macOS/POSIX `<TMPDIR|/tmp>/rapidlink-<uid>/hosts/`，支持 `RAPIDLINK_RUNTIME_DIR` 覆盖）写入带 OS 文件句柄存活锁的 `<pid>-<port>.json` 宿主记录，并响应同端口 `GET /.rapidlink/v1/hosts` 与 `/.rapidlink/v1/info`（附带 `Access-Control-Allow-Private-Network: true`）；
  - 支持初始化携带 `hostType` 与 `metadata`（最大 `256 KB` 文本或二进制元数据）、查询自身运行信息 `hostInfo` 与宿主互发现 `listHosts`；
  - 支持与原生客户端自动协商升级至每连接独占 Fast Track 共享内存加速通道。
- **WASM Worker 宿主引导器（`@rapidlink/host/wasm`）**：
  - 纯 JS/TS 零 Node 原生依赖导出 `WASM_HOST_SAB_PROTOCOL` 与 `buildWasmHostWorkerScript(options)`，在 Worker 线程内桥接 Emscripten WASM 模块与 `SharedArrayBuffer` 多槽协议，并通过 `host-meta` 消息将 Worker 内更新的 `hostType` 与 `metadata` 实时同步回主线程虚拟宿主注册表。

## 宿主实例与销毁

同一 Node.js 环境中的多个 `RuntimeHost` 共享原生服务。第一个成功调用 `init()` 的实例拥有该服务，其他实例可以注册监听，调用 `init()` 会返回 `false`。所有者调用 `destroy()` 将结束会话并清空本轮全部监听，其他实例调用 `destroy()` 只移除自己的监听。服务结束后可以更换所有者。

自定义 `initExport`、`pollExport`、`shutdownExport` 或 `moduleFactoryName` 时，请传入单个导出名（英文字母、数字、下划线或 `$`，首字符不能是数字）。生成脚本时会检查名称，格式有误将抛出 `TypeError`。

使用 WASM Worker 的 `isSab: false` 选项时，应用还需向客户端的 `registerLocalHost` 提供 `createChannel`，负责对接 Worker 的 `postMessage` 消息。

## 调用顺序

`taskAsync`、`streamAsync` 和 `eventAsync` 在正常调度时可并发发送，允许逆序回复。同步等待、业务处理器或完成回调内提交的独立请求会在恢复正常调度后发送。`Promise.all` 仍按输入顺序返回结果。如果后一项依赖前一项完成，请逐项 `await`。

`taskSync`、`streamSync` 和 `eventSync` 自动标记同步等待，按嵌套顺序返回。双方支持时，等待中收到的独立异步请求会在恢复正常调度后派发。异步回复先匹配，完成回调也在正常调度时执行。同步反调需要在当前回调内直接回复。SDK 自动传递调用链标识。同步等待期间，其他调用链的同步请求在进入监听器前收到 `Busy` 错误回复。调用方无需设置或复制 `Sync`。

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

也可以在握手完成时为每条连接单独注册监听。同一连接共享一个 `RuntimeAdapter`，关闭回调结束后自动移除该连接的监听器。全局监听仍会执行，业务应为每个请求指定一个回包方。

```ts
runtimeHost.onOpen(id => {
    const peer = runtimeHost.adapter(id);
    if (!peer) return;
    peer.onTask(({ id, seq, payload }) => {
        peer.reply({ taskId: id, seq, payload });
    });
});
```

`peer.taskSync({ flag, payload }, buffer)` 的第二个参数可省略。容量足够时，`reply.payload` 引用 `buffer` 的有效区间，复用前应先处理本次结果。未提供缓冲区或容量不足时返回独立的完整回复，请求只执行一次。嵌套反调时使用不同的缓冲区。业务错误仍通过 `reply.ctrl` 判断。

> 包内同时导出 `RuntimeHost` 类与默认单例 `runtimeHost`，与其他宿主语言的 `RuntimeHost` 接口保持对称。

## 构建与测试

```bash
npm ci
npm run native:macos:arm64
npm test
npm run test:pack
```

在源码仓库中按目标平台选择 `native:*` 脚本。Windows x64 和 x86 分别使用 `native:win:x64` 和 `native:win:x86`，需准备匹配的 Node 头文件和对应架构的 `node.lib`。Windows ARM64 可通过 `native:win:arm64` 单独构建。在 macOS 或 Windows 上可通过 Zig 运行 `native:linux:x64`、`native:linux:arm64` 或 `native:linux:x86`，Windows 还需要 Ninja。

首版 npm 包提供 macOS 和 Linux 的 x64、ARM64 扩展，以及 Windows 的 x64、x86、ARM64 扩展。发布前设置 `RAPIDLINK_PACKAGE_TARGETS`，检查会核对文件名、实际二进制架构和完整平台清单，拒绝缺失或多余的扩展。

加载器按进程架构选择 `prebuilds/node_host_<platform>_<arch>_v1.0.0.node`。运行时首次加载会校验 ABI 1 和 Envelope 1，版本不符时需要重新构建对应的原生扩展。

`test:pack` 会生成 npm 压缩包，在仓库外离线安装，分别运行 NodeNext 和 Bundler 类型检查，并使用已安装的包执行通信测试。发布前会自动执行这项检查。测试只加载当前进程架构的扩展，发布多平台包时应在各目标平台分别验证。
