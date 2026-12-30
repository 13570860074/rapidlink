[English](./README.md) | 简体中文

# @rapidlink/envelope

`@rapidlink/envelope` 是 RapidLink **零第三方运行时依赖**的纯 TypeScript Envelope 信封编解码库。它只负责协议信封头的封装、校验与探测，将业务 `payload` 视为不透明字节流，不依赖 FlatBuffers、`rapidbuf` 或具体业务 Schema，与原生 C ABI（`envelope`）字节级完全互通。

面向小端平台下的现代浏览器、Web Worker、Electron、Node.js（`>=18`）、Deno 与 Bun 设计，同时提供常规包编解码接口与面向共享内存/同步 RPC 通道的零对象分配热路径接口。

## 特性

- **零运行时依赖**：完全基于 `Uint8Array` 位运算读写，不依赖 `DataView`、`Buffer` 或任何 Node 专属模块。
- **固定 4 字节版本前缀的可演进设计**：所有协议版本固定前 4 字节 `[0..4)` 为小端 `uint32` 版本号，后续字节布局按具体协议版本独立解析与校验（当前为 `EEnvelopeProtoVersion.v1_0_0 = 1`）。
- **与原生 C ABI 字节级对齐**：`v1_0_0` 采用 48 字节、8 字节对齐小端定长信封头（依次为 `version`、`type`、`ctrl`、`id`、`seq`、`causalityId`、`reserved`、`flag`、`payloadLen`）。
- **零对象分配热路径**：`writeEnvelopeHeader` 支持原地直写预分配缓冲区，`readEnvelopePayload` 一步完成头部校验并返回零拷贝负载视图，`encodeEnvelope` 支持传入 `reuseBuffer` 复用发送缓冲。

## 安装

```bash
npm install @rapidlink/envelope
```

## 快速上手

```ts
import {
    EEnvelopeProtoVersion,
    EnvelopeCtrl,
    EnvelopeType,
    decodeEnvelope,
    encodeEnvelope,
    envelopeHeaderSize,
    envelopePayloadLen,
    envelopePayloadVersion,
    readEnvelopePayload,
    writeEnvelopeHeader,
} from "@rapidlink/envelope";

// 1. 常规编码与解码
const packet = encodeEnvelope({
    version: EEnvelopeProtoVersion.v1_0_0,
    type: EnvelopeType.Request,
    ctrl: EnvelopeCtrl.ExpectReply,
    id: 1,
    flag: 1001,
    payload: Uint8Array.of(0xaa, 0xbb, 0xcc),
});

if (packet !== null) {
    const decoded = decodeEnvelope(packet);
    console.log(decoded?.id, decoded?.payload); // 1, Uint8Array(3) [ 170, 187, 204 ]
}

// 2. 零对象分配同步热路径
const sharedBuf = new Uint8Array(4096);
const payload = Uint8Array.of(1, 2, 3, 4);
const headerSize = envelopeHeaderSize(); // v1_0_0 为 48
sharedBuf.set(payload, headerSize);

if (writeEnvelopeHeader(sharedBuf, EnvelopeType.Response, EnvelopeCtrl.None, 7, 0, 1001, payload.byteLength)) {
    const replyPayload = readEnvelopePayload(sharedBuf, headerSize + payload.byteLength, EnvelopeType.Response, 7);
    console.log(replyPayload); // Uint8Array(4) [ 1, 2, 3, 4 ]（零拷贝借用视图）
}

// 3. 流式分块传输时的帧长探测
function peekFrameSize(chunk: Uint8Array): number {
    if (chunk.byteLength < 4) return 0; // 不足 4 字节版本前缀，继续等待数据
    const version = envelopePayloadVersion(chunk);
    if (version === 0) return -1;
    const hdrSize = envelopeHeaderSize(version);
    if (hdrSize === 0) return -1; // 不支持的协议版本
    if (chunk.byteLength < hdrSize) return 0; // 对应版本头部尚未收齐
    return hdrSize + envelopePayloadLen(chunk);
}
```

## 线格式与校验规则

### 版本前缀与 `v1_0_0` 信封头（48 字节小端序）

所有版本统一固定 `[0..4)` 为 `uint32` 协议版本号。在 `EEnvelopeProtoVersion.v1_0_0`（`1`）中，48 字节头部结构如下：

| 偏移 | 字节数 | 字段 | 类型 | 说明 |
| :--- | :--- | :--- | :--- | :--- |
| `0` | `4` | `version` | `uint32` | 协议版本号（`EEnvelopeProtoVersion.v1_0_0 = 1`） |
| `4` | `2` | `type` | `uint16` | 消息大类（`EnvelopeType`） |
| `6` | `2` | `ctrl` | `uint16` | 正交控制位图（`EnvelopeCtrl`） |
| `8` | `8` | `id` | `uint64` | 请求、流或事件关联唯一标识 |
| `16` | `8` | `seq` | `uint64` | 流/事件帧序号（普通请求为 `0`，回复原样回传） |
| `24` | `8` | `causalityId` | `uint64` | 运行时自动管理的调用链标识 |
| `32` | `8` | `reserved` | `uint64` | 预留，运行时发送时置零 |
| `40` | `4` | `flag` | `uint32` | 业务命令标志（`0..0xffffffff`） |
| `44` | `4` | `payloadLen` | `uint32` | 紧随包头之后的不透明业务负载字节长度 |

### `EnvelopeType` 与 `EnvelopeCtrl` 合法组合约束

编解码接口严格校验状态机约束，非法组合或未知控制位均返回 `null`（`writeEnvelopeHeader` 返回 `false`）：

- `EnvelopeCtrl.ExpectReply`（`0x0010`）要求对端回复。与 `Sync` 同时使用时值为 `0x0018`。
- `EnvelopeCtrl.Sync`（`0x0008`）表示发送端正在同步等待，必须与 `ExpectReply` 一起用于请求、流或事件。双方握手声明支持 `syncFlag` 后，RapidLink SDK 按入口自动设置。
- **`EnvelopeType.Request`（`1`）**：禁止携带 `Open` 或 `End`；携带 `ExpectReply` 时 `id` 必须非 `0`（仅当 `ctrl === None` 发送单向通知时允许 `id === 0`）。
- **`EnvelopeType.Response`（`2`）** 的 `id` 必须非 `0`。成功响应使用 `EnvelopeCtrl.None`，错误响应使用 `EnvelopeCtrl.Error`（`0x0004`）。仅响应帧允许设置 `Error` 位。
- **`EnvelopeType.Stream`（`3`）与 `EnvelopeType.Event`（`4`）**：`id` 必须非 `0`，同一帧禁止同时置位 `Open | End`（`ExpectReply` 可与 `Open`、`None`、`End` 正交组合）。
- **`EnvelopeType.Cancel`（`5`）**：`id` 必须非 `0`，且 `ctrl` 必须为 `EnvelopeCtrl.None`。

`IWireEnvelope` 在 `IEnvelope` 基础上增加两个可选的 `bigint` 字段。`decodeEnvelope` 完整保留 64 位精度，`encodeEnvelope` 和 `writeEnvelopeHeader` 在省略这两个字段时写入 `0n`。Host 和 Client 自动管理这些字段。请同时更新两端和编解码库。

### 数值边界与缓冲区生命周期

- **53 位安全整数 `id` / `seq`**：线格式 `id` 与 `seq` 为 64 位无符号整数，JS 侧使用 `0..Number.MAX_SAFE_INTEGER`（`2^53 - 1`）范围内的安全整数 `number` 表示；负数、浮点数或超出安全整数范围的值会被拒绝。单独读取字段时，`envelopePayloadId` 和 `envelopePayloadSeq` 对超出安全整数范围的值返回 `0`。请用 `decodeEnvelope` 校验整帧。
- **精确帧长校验**：`decodeEnvelope(bytes)` 要求缓冲区长度严格等于 `envelopeHeaderSize(version) + payloadLen`，截断或尾部多出额外字节均返回 `null`；复用大缓冲区时请使用 `readEnvelopePayload(bytes, byteLength, ...)` 指定实际有效帧长。
- **零拷贝视图借用**：
  - `decodeEnvelope(bytes).payload` 与 `readEnvelopePayload(...)` 返回直接借用输入缓冲区的 `subarray` 视图，消费期间输入缓冲区应保持不变。
  - `encodeEnvelope(input, reuseBuffer)` 在 `reuseBuffer` 容量足够时会原地写入并返回其 `subarray` 切片（容量不足时自动分配新 `Uint8Array`）；若编码结果需要跨下一次复用周期长期持有，请自行拷贝。

## 构建与校验

```bash
npm run build
npm test
npm run pack:check
```

## 许可证

Apache-2.0
