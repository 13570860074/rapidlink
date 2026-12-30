/** 从包的公开入口加载声明，覆盖 NodeNext 的目录入口与跨文件类型引用。 */
import {
    RuntimeClient, runtimeClient, RuntimeClientApplication, RuntimeStreamType, RuntimeEnvelopeCtrl,
    type IRunHostApp, type IRuntimeEnvelope,
} from "@rapidlink/client";
import { type ConnectManager, type TaskManager, InitHostTask, loadNativeConnectionBinding } from "@rapidlink/client/advanced";
import { EnvelopeCtrl, EnvelopeType, type IEnvelope } from "@rapidlink/envelope";

const shared: RuntimeClient = runtimeClient;
const application: RuntimeClientApplication = shared.application();
const client = new RuntimeClient(application);
const hosts: IRunHostApp[] = await client.runHostAppsAsync();
const { clientId } = await client.connectChannelAsync(hosts[0].hostPort);
client.onEvent((cid, event) => {
    client.send(cid, { type: EnvelopeType.Response, id: event.id, seq: event.seq, flag: event.flag, payload: event.payload });
});
const payload: Uint8Array | null = client.sendRequestSync(clientId, 42, new Uint8Array());
client.closeChannel(clientId);

const connections: ConnectManager = client.connectManager();
const tasks: TaskManager = client.taskManager();
const binding = loadNativeConnectionBinding();
const initFlag: number = InitHostTask.kFlag;

// 业务调用无需构造协议头，通用入口也允许自动分配 ID 和默认空载荷。
const id: number = client.task({ clientId, flag: 42 });
const command: IRuntimeEnvelope | null = client.taskSync({ clientId, flag: 42 });
const result: Promise<IRuntimeEnvelope | null> = client.taskAsync({ clientId, flag: 42 });
const registered: boolean = client.taskAsync({ clientId, flag: 42 }, (cid, reply) => {
    if (reply && (reply.ctrl & RuntimeEnvelopeCtrl.Error)) client.closeChannel(cid);
});
const streamId = client.stream({ clientId, type: RuntimeStreamType.Open, flag: 45 });
client.streamAsync({ clientId, taskId: streamId, payload: new Uint8Array() });
client.streamSync({ clientId, taskId: streamId, type: RuntimeStreamType.End });
const eventId = client.subscribe({ clientId, flag: 46 });
client.unsubscribe({ clientId, eventId });
client.sendSync(clientId, { type: EnvelopeType.Request, flag: 42 });
client.sendAsync(clientId, { type: EnvelopeType.Request, flag: 42, payload: new Uint8Array() });
client.send(clientId, { type: EnvelopeType.Response, id });
client.onTask((cid, message) => {
    client.reply({ clientId: cid, taskId: message.id, seq: message.seq });
    // @ts-expect-error 调用链由 Runtime 维护。
    message.causalityId;
    // @ts-expect-error 版本从连接信息查询。
    message.version;
});
// @ts-expect-error 业务控制位不包含 Sync。
RuntimeEnvelopeCtrl.Sync;
// @ts-expect-error 后续流帧需要 taskId。
client.stream({ clientId, type: RuntimeStreamType.End });
// @ts-expect-error 回复必须提供 ID。
client.send(clientId, { type: EnvelopeType.Response });
// @ts-expect-error 业务调用不可手工传递调用链。
client.taskSync({ clientId, flag: 1, causalityId: 5n });
client.taskAsync({ clientId, flag: 1, onTaskId: taskId => client.cancel({ clientId, taskId }) });
client.send(clientId, { type: EnvelopeType.Event, ctrl: RuntimeEnvelopeCtrl.Open, flag: 77 });
client.sendAsync(clientId, { type: EnvelopeType.Stream, ctrl: RuntimeEnvelopeCtrl.Open });
client.sendAuto(clientId, { type: EnvelopeType.Stream, id: streamId, ctrl: RuntimeEnvelopeCtrl.End });
client.send(clientId, { type: EnvelopeType.Cancel, id });
// @ts-expect-error 单向任务不提供 onTaskId。
client.task({ clientId, flag: 1, onTaskId: () => {} });
// @ts-expect-error 通用入口发送流数据时也需要 id。
client.send(clientId, { type: EnvelopeType.Stream });
// @ts-expect-error 结束流不能分配新 id。
client.sendSync(clientId, { type: EnvelopeType.Stream, ctrl: RuntimeEnvelopeCtrl.End });
// @ts-expect-error 触发事件需要订阅 id。
client.sendAsync(clientId, { type: EnvelopeType.Event });
// @ts-expect-error 取消帧不能等待回复。
client.sendSync(clientId, { type: EnvelopeType.Cancel, id });
// @ts-expect-error 回复帧不能等待回复。
client.sendAsync(clientId, { type: EnvelopeType.Response, id });
// @ts-expect-error 自动选择的等待方式也不接受回复帧。
client.sendAuto(clientId, { type: EnvelopeType.Response, id });
// @ts-expect-error 仅请求、流和事件可注册回复回调。
client.send(clientId, { type: EnvelopeType.Cancel, id }, () => {});
client.send(clientId, { type: EnvelopeType.Stream, ctrl: EnvelopeCtrl.Open });
const raw: IEnvelope = { type: EnvelopeType.Request, id, flag: 1, payload: new Uint8Array() };
client.send(clientId, raw);
tasks.send(clientId, { type: EnvelopeType.Request }, reply => reply?.id);
// @ts-expect-error 高级入口同样不接受给回复帧注册回调。
tasks.send(clientId, { type: EnvelopeType.Response, id }, () => {});
connections.bindChannel(12500, (_cid, host) => {
    // @ts-expect-error 握手失败时 host 为 null。
    host.hostPort;
    if (host) client.connectChannelAsync(host.hostPort);
});
