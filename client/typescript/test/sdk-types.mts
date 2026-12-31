/** 从包的公开入口加载声明，覆盖 NodeNext 的目录入口与跨文件类型引用。 */
import {
    RuntimeAdapter, RuntimeClient, runtimeClient, RuntimeStreamType, RuntimeEnvelopeCtrl,
    type IRunHostApp, type IRuntimeEnvelope, type RuntimeEventHandler,
} from "@rapidlink/client";
import { ChannelClient, RuntimeClientApplication, type ConnectManager, type TaskManager, InitHostTask, loadNativeConnectionBinding } from "@rapidlink/client/advanced";
import { EnvelopeCtrl, EnvelopeType, type IEnvelope } from "@rapidlink/envelope";

const shared: RuntimeClient = runtimeClient;
const application = new RuntimeClientApplication();
const channels = new ChannelClient(application);
const client = new RuntimeClient(application);
const hosts: IRunHostApp[] = await client.runHostAppsAsync();
class ProductAdapter extends RuntimeAdapter {
    constructor(readonly productFlag: number) { super(); }
    queryFast(payload: Uint8Array) { return this.sendRequestSync(this.productFlag, payload); }
    query() { return this.taskSync({ flag: this.productFlag }); }
}
const adapter = new ProductAdapter(12);
const adapterRegistered: boolean = await client.registerAdapterAsync(hosts[0], adapter);
if (adapterRegistered) adapter.query();
client.registerAdapter(12500, new RuntimeAdapter(), ok => console.log(ok), { metadata: "hello" });
adapter.onTask(msg => adapter.reply({ taskId: msg.id, seq: msg.seq }));
adapter.taskAsync({ flag: 1, onTaskId: taskId => adapter.cancel({ taskId }) }, reply => reply?.flag);
adapter.stream({ type: RuntimeStreamType.Open });
adapter.streamAsync({ taskId: 1 }, reply => reply?.id);
adapter.eventAsync({ eventId: 3 }, reply => reply?.payload);
// @ts-expect-error 注册的是实例，构造函数由业务包自己调用。
client.registerAdapterAsync(hosts[0], ProductAdapter);
// @ts-expect-error 单连接调用不能指定其他连接的 ID。
adapter.task({ flag: 1, clientId: 77 });
// @ts-expect-error 适配器也不能省略结束帧的任务 ID。
adapter.streamSync({ type: RuntimeStreamType.End });
const adapters: RuntimeAdapter[] = shared.adapters();
const match: RuntimeAdapter | null = client.findAdapter(adapter.clientId());
const opened = client.onOpen(instance => instance.hostInfo());
client.onClose(instance => instance.clientId());
client.off(opened);
// @ts-expect-error 快速同步请求只对适配器子类开放。
adapter.sendRequestSync(42, new Uint8Array());
// @ts-expect-error 通用发送接口只在高级入口提供。
adapter.send({ type: EnvelopeType.Request });
// @ts-expect-error 业务请求属于单个适配器。
client.task({ flag: 42 });
// @ts-expect-error 直接建立通道请使用高级入口。
client.connectChannelAsync(12500);
// @ts-expect-error 主入口不暴露底层容器。
client.application();
const { clientId } = await channels.connectChannelAsync(hosts[0].hostPort);
channels.onEvent((cid, event) => {
    channels.send(cid, { type: EnvelopeType.Response, id: event.id, seq: event.seq, flag: event.flag, payload: event.payload });
});
const payload: Uint8Array | null = channels.sendRequestSync(clientId, 42, new Uint8Array());
channels.closeChannel(clientId);

const connections: ConnectManager = channels.connectManager();
const tasks: TaskManager = channels.taskManager();
const binding = loadNativeConnectionBinding();
const initFlag: number = InitHostTask.kFlag;

// 业务调用无需构造协议头，通用入口也允许自动分配 ID 和默认空载荷。
const id: number = adapter.task({ flag: 42 });
const command: IRuntimeEnvelope | null = adapter.taskSync({ flag: 42 });
const result: Promise<IRuntimeEnvelope | null> = adapter.taskAsync({ flag: 42 });
const registered: boolean = adapter.taskAsync({ flag: 42 }, reply => {
    if (reply && (reply.ctrl & RuntimeEnvelopeCtrl.Error)) adapter.close();
});
const streamId = adapter.stream({ type: RuntimeStreamType.Open, flag: 45 });
adapter.streamAsync({ taskId: streamId, payload: new Uint8Array() });
adapter.streamSync({ taskId: streamId, type: RuntimeStreamType.End });
const eventId = adapter.subscribe({ flag: 46 });
adapter.unsubscribe({ eventId });
channels.sendSync(clientId, { type: EnvelopeType.Request, flag: 42 });
channels.sendAsync(clientId, { type: EnvelopeType.Request, flag: 42, payload: new Uint8Array() });
channels.send(clientId, { type: EnvelopeType.Response, id });
adapter.onTask(message => {
    adapter.reply({ taskId: message.id, seq: message.seq });
    // @ts-expect-error 调用链由 Runtime 维护。
    message.causalityId;
    // @ts-expect-error 版本从连接信息查询。
    message.version;
});
// @ts-expect-error 业务控制位不包含 Sync。
RuntimeEnvelopeCtrl.Sync;
// @ts-expect-error 后续流帧需要 taskId。
adapter.stream({ type: RuntimeStreamType.End });
// @ts-expect-error 回复必须提供 ID。
channels.send(clientId, { type: EnvelopeType.Response });
// @ts-expect-error 业务调用不可手工传递调用链。
adapter.taskSync({ flag: 1, causalityId: 5n });
adapter.taskAsync({ flag: 1, onTaskId: taskId => adapter.cancel({ taskId }) });
channels.send(clientId, { type: EnvelopeType.Event, ctrl: RuntimeEnvelopeCtrl.Open, flag: 77 });
channels.sendAsync(clientId, { type: EnvelopeType.Stream, ctrl: RuntimeEnvelopeCtrl.Open });
channels.sendAuto(clientId, { type: EnvelopeType.Stream, id: streamId, ctrl: RuntimeEnvelopeCtrl.End });
channels.send(clientId, { type: EnvelopeType.Cancel, id });
// @ts-expect-error 单向任务不提供 onTaskId。
adapter.task({ flag: 1, onTaskId: () => {} });
// @ts-expect-error 通用入口发送流数据时也需要 id。
channels.send(clientId, { type: EnvelopeType.Stream });
// @ts-expect-error 结束流不能分配新 id。
channels.sendSync(clientId, { type: EnvelopeType.Stream, ctrl: RuntimeEnvelopeCtrl.End });
// @ts-expect-error 触发事件需要订阅 id。
channels.sendAsync(clientId, { type: EnvelopeType.Event });
// @ts-expect-error 取消帧不能等待回复。
channels.sendSync(clientId, { type: EnvelopeType.Cancel, id });
// @ts-expect-error 回复帧不能等待回复。
channels.sendAsync(clientId, { type: EnvelopeType.Response, id });
// @ts-expect-error 自动选择的等待方式也不接受回复帧。
channels.sendAuto(clientId, { type: EnvelopeType.Response, id });
// @ts-expect-error 仅请求、流和事件可注册回复回调。
channels.send(clientId, { type: EnvelopeType.Cancel, id }, () => {});
channels.send(clientId, { type: EnvelopeType.Stream, ctrl: EnvelopeCtrl.Open });
const raw: IEnvelope = { type: EnvelopeType.Request, id, flag: 1, payload: new Uint8Array() };
channels.send(clientId, raw);
tasks.send(clientId, { type: EnvelopeType.Request }, reply => reply?.id);
// @ts-expect-error 高级入口同样不接受给回复帧注册回调。
tasks.send(clientId, { type: EnvelopeType.Response, id }, () => {});
connections.bindChannel(12500, (_cid, host) => {
    // @ts-expect-error 握手失败时 host 为 null。
    host.hostPort;
    if (host) channels.connectChannelAsync(host.hostPort);
});

const onUpdate: RuntimeEventHandler = msg => msg.payload;
const update = adapter.subscribe(46, onUpdate);
adapter.subscribe(46, null, async msg => msg.payload);
adapter.subscribe({ flag: 46, payload: Uint8Array.of(1) }, msg => msg.payload);
adapter.unsubscribe(update);
adapter.unsubscribe(onUpdate);
// @ts-expect-error 传入过滤参数时还需要回调。
adapter.subscribe(46, Uint8Array.of(1));
// @ts-expect-error 自动回执只接受业务字节。
adapter.subscribe(46, () => "invalid");

const receiver = new Uint8Array(64);
const buffered: IRuntimeEnvelope | null = adapter.taskSync({ flag: 42 }, receiver);
adapter.taskSync({ flag: 42 }, null);
