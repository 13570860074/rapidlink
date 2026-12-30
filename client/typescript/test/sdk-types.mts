/** 从包的公开入口加载声明，覆盖 NodeNext 的目录入口与跨文件类型引用。 */
import { RuntimeClient, runtimeClient, RuntimeClientApplication, type IRunHostApp } from "@rapidlink/client";
import { type ConnectManager, type TaskManager, InitHostTask, loadNativeConnectionBinding } from "@rapidlink/client/advanced";
import { EnvelopeType } from "@rapidlink/envelope";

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
