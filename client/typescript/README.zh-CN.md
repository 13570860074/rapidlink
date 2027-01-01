[English](./README.md) | 简体中文

# @rapidlink/client

`@rapidlink/client` 用于发现宿主、发送任务和监听事件。唯一的运行时依赖是 npm 上的 `@rapidlink/envelope`。

客户端仅支持 Envelope v1。原生扩展和 TypeScript 编解码器均使用 48 字节定长包头。

npm 包内置 Windows ARM64 原生扩展。在 Windows ARM 设备上，ARM64 版 Node.js 或 Electron 加载 ARM64 扩展，x64 进程加载 x64 扩展。

## 双入口条件导出

- **Node.js / Electron 入口（`"import"` -> `./dist/index.js`）**：自动按平台架构加载 `prebuilds/node_client_<platform>_<arch>_v1.0.0.node`（直接通过本地 OS 文件锁宿主表零网络探测发现本机在线宿主、自动升级每连接独占 Fast Track 共享内存通道、支持原生 `sendSync` / `sendRequestSync` 同步 RPC）。只有缺少本平台预构建文件时，运行时才会回退到 HTTP 发现和 WebSocket。
- **浏览器入口（`"browser"` -> `./dist/browser.js`）**不引用 `node:*` 模块。浏览器通过 `12500..12529` 中的在线宿主请求 `GET /.rapidlink/v1/hosts`，返回的列表可包含更高端口。若这些入口全部不可用，已知端口时仍可调用 `client.registerAdapterAsync(port, adapter)` 直连。通过 `WasmSabHub` / `WasmSabChannel`（`SharedArrayBuffer` + `Atomics.wait`）支持同页 Worker 内 WASM 宿主（虚拟端口 `100001+`，实时同步 `hostType` 与 `metadata`）的同步/异步零拷贝通信。

### 原生扩展兼容性

- 加载时检查 Client ABI 1 和当前 `@rapidlink/envelope` 的协议版本。文件损坏、版本不一致或初始化失败时，`await client.init()` 会抛出错误。显式调用 `loadNativeConnectionBinding()` 时，缺少文件也会抛出错误。
- 同一个 Node.js 环境可以创建多个 `RuntimeClient`。另一个 Worker 同时加载同一原生扩展会收到 `ERR_RAPIDLINK_NATIVE_IN_USE`。原环境退出才释放所有权。需要多线程计算时，可让一个线程负责 CAD 连接，其他 Worker 通过消息传递提交任务。

## SDK 入口

插件从主入口导入 `RuntimeClient` 和 `RuntimeAdapter`。一个客户端可以管理多个宿主连接，每个适配器只绑定一条连接。宿主业务包负责创建适配器，RapidLink 负责握手、路由和销毁。

| 入口 | 主要导出 |
| --- | --- |
| `@rapidlink/client` | `RuntimeClient`、默认实例 `runtimeClient`、`RuntimeAdapter`、宿主与连接选项、业务消息类型和枚举 |
| `@rapidlink/client/advanced` | `ChannelClient`、`RuntimeClientApplication`、原生绑定、管理器、控制协议、端口常量、WASM 通道和本地宿主注册接口 |

`RuntimeClient` 提供以下 11 个方法。

| 用途 | 方法 |
| --- | --- |
| 生命周期 | `init()`、`destroy()` |
| 发现宿主 | `runHostApps(callback, options?)`、`runHostAppsAsync(options?)` |
| 注册现有实例 | `registerAdapter(host, adapter, callback, options?)`、`registerAdapterAsync(host, adapter, options?)` |
| 查询连接 | `adapters()`、`findAdapter(clientId)` |
| 全局监听 | `onOpen(adapter => …)`、`onClose(adapter => …)`、`off(listenerId)` |

Node 和浏览器各自的两个入口共享实现。手动部署浏览器产物时应保留构建生成的相邻模块。

## 按连接使用 RuntimeAdapter

业务包可以继承 `RuntimeAdapter`，自己决定构造参数和业务方法。调用方把创建好的实例交给 `RuntimeClient`，无需向客户端登记类名或构造函数。

```ts
import { RuntimeAdapter, RuntimeClient } from "@rapidlink/client";

class ArxAdapter extends RuntimeAdapter {
    constructor(readonly queryFlag: number) { super(); }

    queryColor() {
        return this.taskAsync({ flag: this.queryFlag });
    }
}

const client = new RuntimeClient();
await client.init();
try {
    client.onOpen(adapter => console.log("已连接", adapter.hostInfo()?.processId));
    const hosts = await client.runHostAppsAsync();
    const instances = hosts.filter(app => app.hostType === "acad2024");
    await Promise.all(instances.map(async app => {
        const cad = new ArxAdapter(1001);
        if (!await client.registerAdapterAsync(app, cad)) return;
        console.log(app.processId, await cad.queryColor());
    }));
} finally {
    client.destroy();
}
```

- `registerAdapterAsync(host, adapter, options?)` 返回 `Promise<boolean>`。回调形式是 `registerAdapter(host, adapter, ok => { ... }, options?)`。两者都接受发现结果或端口号，使用相同的 `metadata` 和 `onBeforeExpose` 选项。钩子执行时已可通过适配器发送初始化请求，成功打开后才交付注册结果。
- 每条连接使用一个实例。握手失败或钩子拒绝后可以重试。正在注册或已经打开过的对象不能再次绑定。调用 `adapter.close()` 仅关闭本连接，断开后 `clientId()` 为 0，`hostInfo()` 为 `null`。
- 适配器的任务、流、订阅、事件、回复及取消接口省略 `clientId`。异步完成回调只接收回复或 `null`。同步反调继续使用原调用链，处理器在同步等待中应当场调用 `reply` 或 `replyError`。
- `client.adapters()` 返回当前已公开且在线的实例快照，`client.findAdapter(id)` 返回注册时的对象或 `null`。握手中的连接、已关闭的连接和高级入口直接建立的通道不在列表中。
- `client.onOpen` 和 `client.onClose` 都收到原实例。打开时可以查到它，关闭通知前它已从连接表移除。适配器自己的 `onOpen` 和 `onClose` 不接收参数。可用实例本身作为业务会话表的键。
- `adapter.off(listenerId)` 只移除 `onTask`、`onEvent` 等通用监听。`subscribe` 登记的回调用 `unsubscribe` 移除。

## 业务调用

已建立连接后，在对应适配器上调用任务方法，只需传业务 `flag` 和可选的二进制载荷。以下示例用 `taskAsync` 查询颜色，并为宿主发来的查询提供同步回复。

```ts
import { RuntimeAdapter, RuntimeEnvelopeCtrl } from "@rapidlink/client";

async function queryColor(cad: RuntimeAdapter, readColor: () => Uint8Array) {
    const listener = cad.onTask(message => {
        if (message.flag !== 1001) {
            if (message.ctrl & RuntimeEnvelopeCtrl.ExpectReply) cad.replyError({ taskId: message.id, seq: message.seq });
            return;
        }
        if (message.ctrl & RuntimeEnvelopeCtrl.ExpectReply) {
            cad.reply({ taskId: message.id, seq: message.seq, payload: readColor() });
        }
    });
    try {
        const result = await cad.taskAsync({ flag: 1001 });
        if (!result) throw new Error("请求未完成");
        if (result.ctrl & RuntimeEnvelopeCtrl.Error) throw new Error("宿主返回错误");
        return result.payload;
    } finally {
        cad.off(listener);
    }
}
```

| 用途 | 单向 | 同步 | 异步 |
| --- | --- | --- | --- |
| 普通任务 | `task` | `taskSync` | `taskAsync` |
| 流 | `stream` | `streamSync` | `streamAsync` |
| 事件帧 | `event` | `eventSync` | `eventAsync` |

- `task` 和 `stream` 成功返回非零 ID，失败返回 0。流通过 `type: RuntimeStreamType.Open` 打开，后续帧使用返回的 `taskId`，以 `RuntimeStreamType.End` 结束。
- 触发或退订事件须传入 `eventId`。省略 `flag` 或传入 `0` 会沿用对应订阅的值，非零值只对当前帧生效。
- 异步入口默认返回 Promise。附加回调 `(reply) => void` 时，返回是否提交成功。可用 `taskAsync` 的 `onTaskId` 获取在途 ID，再调用 `cancel({ taskId })`。传入非零 `seq` 可只取消一帧。
- `reply` 和 `replyError` 按连接、任务 ID、帧序号匹配，一次请求只能成功回复一次。同步等待中收到的反调应在处理器返回前回复或取消。
- `IRuntimeEnvelope` 只包含 `type`、`ctrl`、`id`、`seq`、`flag` 和 `payload`。控制位使用 `RuntimeEnvelopeCtrl`。省略载荷时默认空字节。
- `adapter.taskSync({ flag, payload }, buffer)` 的第二个参数可省略。容量足够时，`reply.payload` 引用 `buffer` 的有效区间，复用前应先处理本次结果。未提供缓冲区或容量不足时返回独立的完整回复，请求只执行一次。嵌套反调时使用不同的缓冲区。业务错误仍通过 `reply.ctrl` 判断。
- 子类可用 `protected sendRequestSync(flag, payload)` 直接读取同步回复的字节视图。下一次同步调用可能覆盖这块内存，跨调用保存时请立即复制。

## 事件订阅

同一条连接上，`flag` 和过滤参数的字节内容都相同，就只向 Host 发送一次 Open。省略参数、`null` 和零长度数组等价。SDK 保存过滤参数的副本，登记后可以复用原缓冲区。

```ts
import type { IRuntimeEnvelope } from "@rapidlink/client";

const filter = Uint8Array.of(1, 2);
const refresh = (msg: IRuntimeEnvelope) => console.log(msg.payload);
const first = adapter.subscribe(42, filter, refresh);
const second = adapter.subscribe(42, Uint8Array.of(1, 2), msg => console.log(msg.id));

adapter.unsubscribe(first);  // 只移除 refresh，second 继续接收
adapter.unsubscribe(second); // 最后一份登记释放，向 Host 发送 End
```

- `subscribe(flag, handler)`、`subscribe(flag, payload, handler)` 和 `subscribe({ flag, payload }, handler)` 都返回独立的本地句柄，失败返回 `0`。同一个函数可重复登记。`unsubscribe(handle)` 只移除一次，`unsubscribe(handler)` 移除本连接上该函数的全部登记。收到远端 End 或断连会自动清理。
- 回调按登记顺序执行，本轮内增删回调从下一次派发生效。某个回调抛错不会中止其他回调。Host 要求回执时，SDK 只回复一次，使用最后一个返回的 `Uint8Array`，没有则回复空字节。正常派发按顺序等待 Promise，同步反调等待栈内只采用当场返回的结果。手动回复或取消后不会重复回包。
- 需要主动触发时，`subscribe({ flag, payload })` 返回原始 `eventId`。重复调用共用该 ID，每次都要配对 `unsubscribe({ eventId })`。只有一份原始登记且没有回调时，可用 `subscribe({ eventId, flag, payload })` 更新条件。共享或冲突时更新返回 `0`。
- 回调句柄仅用于退订。触发时使用原始 `eventId` 或收到的 `message.id`。匹配到订阅回调的事件优先交给这一组回调，其他事件沿用 `onEvent`。最后一次 End 提交失败时保留登记，可以重试。

## 高级入口与迁移

原先写在 `RuntimeClient` 上的业务方法移到了 `RuntimeAdapter`。例如 `client.taskSync({ clientId, flag })` 改用 `adapter.taskSync({ flag })`。需要按 ID 操作、控制通用帧或调试底层服务时，从高级入口导入 `ChannelClient`。它可以独立使用，也可以与主入口共用一个应用容器。

```ts
import { RuntimeClient } from "@rapidlink/client";
import { ChannelClient, RuntimeClientApplication } from "@rapidlink/client/advanced";

const application = new RuntimeClientApplication();
const client = new RuntimeClient(application);
const channels = new ChannelClient(application);
await client.init();
try {
    channels.onOpen(id => console.log("通道已打开", id));
    // 两个入口共用该容器的连接、任务和监听器。
    const { clientId } = await channels.connectChannelAsync(12500);
    if (clientId) channels.closeChannel(clientId);
} finally {
    client.destroy();
}
```

- 默认构造的两个实例各自拥有独立的连接表。显式共用容器时只需初始化和销毁一次，任一入口调用 `destroy()` 都会关闭该容器的所有连接。
- `ChannelClient` 的连接通知接收 ID。业务消息优先派发给该连接的适配器，适配器未监听的类别才交给共用容器的 `ChannelClient` 全局处理器。
- 通过 `app.envelopeProtoVersion` 读取 Envelope 版本，通过高级入口的 `CONTROL_WIRE_VERSION` 读取控制协议版本。
- 自定义 `ConnectService` 需要实现 `hasClient(clientId)`，只接受本实例持有的连接。直接驱动内部任务层时，连接就绪后通过 `prepareClient(clientId, envelopeVersion)` 登记一次，再派发消息和打开事件。
- 通用 `send` 仅在发起请求、打开流或订阅事件时自动分配 ID。后续帧、回复和取消都要带 `id`。
- `sendSync`、`sendAsync`、`sendAuto` 和带回复回调的 `send` 接受 `IRuntimeWaitOptions`，用于请求、流和事件。回复和取消请用 `reply`、`replyError`、`cancel` 或不带回调的 `send`。
- JavaScript 直接把 `Response` 交给 `sendSync`、`sendAsync` 或 `sendAuto` 时，运行时仍会单向发送匹配的回复，结果为 `null`。这些入口收到 `Cancel` 会返回 `null`，不会撤销任务。给 `send` 的回复或取消帧附加回调会返回 `0`，不发送。

## 连接能力与自动调用

- 每个适配器只操作自己绑定的连接。多个实例可以共享原生模块，同一 JS 线程上的同步等待状态也会共享。
- 原生连接支持并行建连。每个连接在 `onBeforeExpose` 执行前已登记协议版本并更新通道状态，可以立即发送请求，无需等待其他连接完成。
- 共享内存升级失败时可继续使用 WebSocket。已启用的快通道故障会关闭该连接，运行时不会跨通道重发。使用 WASM 且无法启用 `SharedArrayBuffer` 时，需要应用提供 `createChannel` 接入 Worker 消息。
- `onBeforeExpose` 是同步初始化钩子，可以发送初始化请求。返回 `false`、抛错、关闭连接或销毁实例时，适配器注册返回 `false`，直接通道返回 `{ clientId: 0, app: null }`，未公开的连接不会触发业务层的 `onOpen` 或 `onClose`。
- 断连或调用 `adapter.close()` 时，先交付已匹配的回复，再以 `null` 结算仍在等待的请求，最后派发 `onClose`。同步等待中发生的断连会在当前调用栈退出后通知，监听器应保留到收到关闭通知。
- `destroy()` 会在返回前用 `null` 结算尚未派发的专属回调和异步请求，包括已匹配但仍在排队的回复。已公开连接的 `onClose` 只派发一次。Promise 的 `then` 和 `await` 续体仍可能在 `onClose` 或 `destroy()` 返回后执行。
- 每个连接按 `id` 和 `seq` 匹配回复。手动设置 `ExpectReply` 且省略回调时，由 `onReply` 接收回复。在途键重复时，`send` 返回 `0`，同步及异步等待接口返回 `null`。取消后建议使用新 ID，避免迟到回复与显式复用同一键的新请求混淆。
- Node 中 `adapter.unref()` 只释放该连接的保活引用。正在等待回复的请求仍会保活到回复、取消或断开。浏览器无需保活定时器。
- `adapter.isFastChannel()` 表示当前连接是否使用 Native 共享内存或 WASM SAB。
- `adapter.supportsSync()` 表示当前连接及线程是否具备显式同步调用能力。
- `sendAuto()` 在 Native 加速通道上优先使用同步调用。浏览器 WebSocket 默认异步。WASM 默认异步，开启 `allowSyncAuto` 后还需线程允许 `Atomics.wait` 且通道实现 `sendSync`。
- 同步等待持续到收到回复、取消或连接关闭。浏览器长轮询的 10 秒续期不会中断业务请求。
- 同一 JS 线程上的客户端实例共用 64 层同步调用上限。第 65 层的 `sendSync` 或 `sendRequestSync` 在发送前返回 `null`。已有调用可逐层返回，退栈后能继续使用同一连接。
- 宿主取消整条流时，`seq=0` 会让当前连接上同 ID 的全部同步与异步调用返回 `null`。非零序号只取消指定帧。匹配出站等待后不会重复触发 `onCancel`。
- `sendSync` 和 `sendRequestSync` 自动标记同步等待，`sendAuto` 按实际选用的路径处理。`sendAsync` 和带回调的 `send` 发起异步请求。普通单向 `send` 直接发送。调用方无需填写或透传 `Sync`，业务回调中的控制位保持原样。
- 双方支持时，等待期间到达的独立异步请求会在当前 JS 栈退出后派发。同链同步反调可以进入，也可以带出同流或同订阅的前序帧。`isWaitingSync()` 为真时，带 `ExpectReply` 的回调应当场回复。SDK 自动传递调用链标识。同步等待期间，其他调用链的同步请求在进入监听器前收到 `Busy` 错误回复。
- 在同步等待、业务处理器或异步完成回调内，`sendAsync` 和带回调或 `ExpectReply` 的请求会先登记，当前 JS 调用栈退出后再发送。同步等待期间匹配到的异步回复也在退出后派发。单向消息直接发送。同流或同订阅的同步、单向帧会先发出排队的前序帧。
- 浏览器退出同步轮询后通过 WebSocket 发送延期请求。若有需要回复的前序帧随同步轮询发出，最外层退出时会额外发送一次 Wheel Reset，取回已排队的消息。
- 同步 XHR 传输失败、HTTP 状态异常、响应帧不完整或 Wheel Reset 失败时，客户端关闭当前连接以解除宿主等待，尚未完成的请求返回 `null`。已执行的任务不会自动回滚或重发。正常的空响应会继续轮询。
- 直接使用原生绑定或 `WasmSabChannel.sendSync` 时，传入帧必须带 `ExpectReply`。上层 `ChannelClient.sendSync` 会为请求、流和事件自动补齐该标记。

单帧上限为 64 MiB，含 48 字节的 Envelope v1 包头，单帧负载最多 67,108,816 字节。浏览器同步 XHR 按入队顺序合并完整帧，每批最多 64 MiB。多帧合计超限时客户端自动分批上传，最后一批才进入长轮询。单个模型超过单帧容量时，请使用 Stream 分多帧传送。

SAB 头部索引 8 用于协调多个 Worker 的连接编号。槽位索引 6 是 `SLOT_REP_NOTIFY_SEQ`，索引 7 是 `SLOT_REP_WAITING`。

## 构建与测试

在 `client/typescript` 目录运行 `npm ci`。锁文件指定从 npm 安装 `@rapidlink/envelope@1.2.0`。联合验收时，通过 `RAPIDLINK_TEST_PACKAGES` 指定同一批次的三个 npm 归档。跨进程测试还需要双方的原生扩展和 Host 的 TypeScript 包。

在源码仓库中可运行 `npm run native:win:arm64` 构建 Windows ARM64 扩展，需要 Visual Studio 的 C++ ARM64 构建工具和 `arm64/node.lib`。在 macOS 或 Windows 上可通过 Zig 运行 `native:linux:x64`、`native:linux:arm64` 或 `native:linux:x86` 构建 glibc Linux 扩展，Windows 还需要 Ninja。

| 命令 | 检查内容 |
| --- | --- |
| `npm test` | 构建 SDK，检查 NodeNext 和 Bundler 声明并执行测试。允许跳过缺少构建产物的可选用例。 |
| `npm run test:integration` | 预先加载双方原生扩展，缺少依赖时直接失败。 |
| `npm run test:pack` | 在临时目录安装真实 npm 压缩包，验证许可证、浏览器打包、类型声明、跨进程调用、版本错误与缺包回退。 |
| `node test/sync-async.stress.mjs host-async 1000` | 验证异步改色不会插入连续同步查询。另可用 `host-sync`、`plugin-ui` 检查其他入口。 |
| `node test/sync-async.stress.mjs wakeup 10000` | Host 退出同步等待后，由 Client 的下一条延期请求唤醒，不发额外的探测消息。 |
| `node test/sync-async.stress.mjs reply-wakeup 10000` | Client 退出同步等待后，由 Host 的下一条延期请求唤醒，检查反向通道。 |

`npm pack` 会重建 TypeScript 产物。要分发的各平台原生文件需提前放入 `prebuilds/`。`npm publish` 前需设置 `RAPIDLINK_PACKAGE_TARGETS`。清单须与包内平台完全一致，首版包含 macOS 和 Linux 的 x64、ARM64 扩展，以及 Windows 的 x64、x86、ARM64 扩展。安装测试加载当前 Node.js 进程架构的原生代码。
