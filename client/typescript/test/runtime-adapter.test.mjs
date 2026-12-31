import assert from "node:assert/strict";
import test from "node:test";
import { RuntimeAdapter, RuntimeClient, RuntimeStreamType } from "@rapidlink/client";
import { ChannelClient, RuntimeClientApplication, InitHostTask, registerLocalHost } from "@rapidlink/client/advanced";
import { EnvelopeCtrl, EnvelopeType, decodeEnvelope, encodeEnvelope } from "@rapidlink/envelope";
import { browserUrl } from "./support.mjs";

const { Request, Response, Cancel, Stream, Event } = EnvelopeType;
const { ExpectReply, Error: ErrorFlag } = EnvelopeCtrl;

// 使用真实的本地通道握手和任务派发，只控制宿主何时完成握手及何时回包。
async function setup(t) {
    const application = new RuntimeClientApplication();
    const client = new RuntimeClient(application);
    const channelsApi = new ChannelClient(application);
    await client.init();
    const channels = [];
    const host = registerLocalHost({
        hostType: "cad",
        createChannel(clientId, hostPort) {
            const frames = [];
            const channel = {
                frames, isOpen: () => true,
                onMsg(fn) { this.receive = fn; },
                onClose(fn) { this.closed = fn; },
                close() {},
                send(bytes) {
                    frames.push(decodeEnvelope(bytes.slice()));
                    return true;
                },
                hello() {
                    this.receive(encodeEnvelope({
                        type: Request, id: 0, flag: InitHostTask.kFlag,
                        payload: InitHostTask.encode({ hostType: "cad", processId: 42, hostPort, clientId, syncFlag: true }),
                    }));
                },
                push(type, id, ctrl = 0, flag = 10) {
                    this.receive(encodeEnvelope({ type, id, ctrl, flag, seq: 0, payload: Uint8Array.of(9) }));
                },
            };
            channels.push(channel);
            return channel;
        },
    });
    t.after(() => { client.destroy(); host.dispose(); });
    const app = (await client.runHostAppsAsync()).find(item => item.hostPort === host.hostPort);
    assert.ok(app);
    return { client, channelsApi, channels, app };
}

test("跨 SDK 副本绑定已有子类实例，钩子、打开通知和回调按序使用同一对象", async t => {
    const { client, channels, app } = await setup(t);
    const browser = await import(browserUrl);
    assert.notEqual(browser.RuntimeAdapter, RuntimeAdapter);
    class CadAdapter extends browser.RuntimeAdapter {
        constructor(flag) { super(); this.flag = flag; }
        query() { return this.task({ flag: this.flag }); }
    }
    const cad = new CadAdapter(1729);
    const trace = [];
    cad.onOpen(() => trace.push(["open", cad.clientId(), cad.hostInfo()?.processId]));
    cad.onClose(() => trace.push(["close", cad.clientId()]));
    assert.equal(cad.query(), 0);
    assert.equal(await cad.taskAsync({ flag: 1 }), null);
    assert.equal(cad.taskAsync({ flag: 1 }, assert.fail), false);
    assert.equal(cad.hostInfo(), null);
    client.registerAdapter(app, cad, ok => trace.push(["done", ok]), {
        metadata: "hello",
        onBeforeExpose(id, host) {
            trace.push(["before", id, host === cad.hostInfo()]);
            return cad.query() > 0;
        },
    });
    assert.equal(channels.length, 1);
    assert.equal(await new RuntimeClient().registerAdapterAsync(app, cad), false);
    channels[0].hello();
    const id = cad.clientId();
    assert.ok(id);
    assert.equal(channels[0].frames[1].flag, 1729);
    assert.deepEqual(trace, [["before", id, true], ["open", id, 42], ["done", true]]);
    assert.equal(await client.registerAdapterAsync(app, cad), false);
    assert.equal(cad.ref().unref(), cad);
    cad.close();
    assert.deepEqual(trace.at(-1), ["close", 0]);
    assert.equal(cad.query(), 0);
    assert.equal(await client.registerAdapterAsync(app, cad), false);
    assert.equal(channels.length, 1);
});

test("客户端只列出已公开的适配器，按实例通知打开和关闭，直接通道不在列表中", async t => {
    const { client, channelsApi, channels, app } = await setup(t);
    const a = new RuntimeAdapter(), b = new RuntimeAdapter();
    const trace = [];
    const open = client.onOpen(adapter => trace.push(["open", adapter, client.findAdapter(adapter.clientId())]));
    const close = client.onClose(adapter => trace.push(["close", adapter, client.adapters().includes(adapter)]));
    const raw = channelsApi.connectChannelAsync(app.hostPort);
    channels[0].hello();
    const { clientId } = await raw;
    assert.ok(clientId);
    assert.equal(client.findAdapter(clientId), null);
    let before;
    const first = client.registerAdapterAsync(app, a, {
        onBeforeExpose(id) {
            before = [client.adapters(), client.findAdapter(id)];
            return true;
        },
    });
    const second = client.registerAdapterAsync(app, b);
    assert.deepEqual(client.adapters(), []);
    channels[1].hello();
    assert.equal(await first, true);
    assert.deepEqual(before, [[], null]);
    assert.equal(client.off(open), true);
    channels[2].hello();
    assert.equal(await second, true);
    const list = client.adapters();
    assert.equal(list.length, 2);
    assert.equal(list[0], a);
    assert.equal(list[1], b);
    list.pop();
    assert.equal(client.adapters().length, 2);
    const id = a.clientId();
    assert.equal(client.findAdapter(id), a);
    assert.equal(client.findAdapter(b.clientId()), b);
    a.close();
    assert.equal(client.findAdapter(id), null);
    assert.deepEqual(client.adapters(), [b]);
    assert.equal(client.off(close), true);
    b.close();
    channelsApi.closeChannel(clientId);
    assert.deepEqual(client.adapters(), []);
    assert.deepEqual(trace, [["open", a, a], ["close", a, false]]);
    assert.equal(trace[0][1], a);
    assert.equal(trace[1][1], a);
});

test("握手中取消、拒绝和销毁允许重试，打开后立即关闭不能复用", async t => {
    const { client, channels, app } = await setup(t);
    const adapter = new RuntimeAdapter();
    const trace = [];
    adapter.onOpen(() => { trace.push("open"); adapter.close(); });
    adapter.onClose(() => trace.push("close"));
    assert.equal(await client.registerAdapterAsync(app, RuntimeAdapter), false);
    assert.equal(await client.registerAdapterAsync(app, { clientId() { return 1; } }), false);
    assert.equal(await client.registerAdapterAsync(app, Object.create(adapter)), false);
    const pending = client.registerAdapterAsync(app.hostPort, adapter);
    adapter.close();
    channels[0].hello();
    assert.equal(await pending, false);
    const rejected = client.registerAdapterAsync(app, adapter, { onBeforeExpose: () => false });
    channels[1].hello();
    assert.equal(await rejected, false);
    assert.equal(adapter.clientId(), 0);
    assert.deepEqual(trace, []);
    const aborted = client.registerAdapterAsync(app, adapter);
    client.destroy();
    assert.equal(await aborted, false);
    await client.init();
    const closed = client.registerAdapterAsync(app, adapter);
    channels[3].hello();
    assert.equal(await closed, false);
    assert.deepEqual(trace, ["open", "close"]);
    assert.equal(await client.registerAdapterAsync(app, adapter), false);
});

test("自定义通道在握手中抛错只结算一次，重试成功后旧握手不会再触发", async t => {
    const { client, channels, app } = await setup(t);
    const adapter = new RuntimeAdapter();
    const results = [];
    let closed = 0;
    const broken = registerLocalHost({
        hostType: "broken",
        createChannel: () => ({
            isOpen: () => true,
            onMsg() {}, onClose() {}, close() { closed++; },
            send() { throw new Error("handshake failed"); },
        }),
    });
    t.after(() => broken.dispose());
    client.registerAdapter(broken.hostPort, adapter, ok => results.push(ok));
    assert.deepEqual(results, [false]);
    assert.equal(closed, 1);
    const retry = client.registerAdapterAsync(app, adapter);
    channels[0].hello();
    assert.equal(await retry, true);
    client.destroy();
    assert.deepEqual(results, [false]);
    assert.equal(closed, 1);
});

test("连接独立派发，未监听的类别回退至 ChannelClient，异常和无监听器沿用自动回错", async t => {
    const { client, channelsApi, channels, app } = await setup(t);
    const a = new RuntimeAdapter(), b = new RuntimeAdapter();
    const pending = Promise.all([client.registerAdapterAsync(app, a), client.registerAdapterAsync(app, b)]);
    channels[1].hello();
    channels[0].hello();
    assert.deepEqual(await pending, [true, true]);
    assert.notEqual(a.clientId(), b.clientId());
    const trace = [];
    const global = channelsApi.onTask((id, env) => trace.push(["global", id, env.id]));
    const local = a.onTask(env => trace.push(["a", env.id]));
    b.onStream(env => trace.push(["stream", env.id]));
    a.onEvent(env => trace.push(["event", env.id]));
    a.onCancel(env => trace.push(["cancel", env.id]));
    b.onReply(env => trace.push(["reply", env.id]));
    channels[0].push(Request, 2);
    channels[1].push(Request, 2);
    channels[1].push(Stream, 4);
    channels[0].push(Event, 6);
    channels[0].push(Cancel, 8);
    channels[1].push(Response, 10);
    assert.equal(a.off(local), true);
    channels[0].push(Request, 12);
    assert.deepEqual(trace, [
        ["a", 2], ["global", b.clientId(), 2], ["stream", 4], ["event", 6],
        ["cancel", 8], ["reply", 10], ["global", a.clientId(), 12],
    ]);
    channelsApi.off(global);
    channels[0].push(Request, 14, ExpectReply);
    a.onTask(async () => { throw new Error("handler"); });
    channels[0].push(Request, 16, ExpectReply);
    await new Promise(resolve => setImmediate(resolve));
    assert.deepEqual(channels[0].frames.slice(1).map(f => [f.type, f.id, f.ctrl]), [
        [Response, 14, ErrorFlag], [Response, 16, ErrorFlag],
    ]);
    assert.equal(channels[1].frames.length, 1);
    a.task({ clientId: b.clientId(), flag: 101 });
    assert.equal(channels[0].frames.at(-1).flag, 101);
    const eventId = a.subscribe({ flag: 102 });
    assert.ok(a.event({ eventId }) && a.unsubscribe({ eventId }));
    const taskId = a.stream({ type: RuntimeStreamType.Open, flag: 103 });
    assert.ok(a.stream({ type: RuntimeStreamType.End, taskId }));
    assert.equal(channels[1].frames.length, 1);
    a.close();
    assert.equal(a.clientId(), 0);
    assert.ok(b.task({ flag: 1 }));
});

test("适配器关闭、远端断开和销毁都先结束在途任务，关闭通知恰好一次", async t => {
    const { client, channels, app } = await setup(t);
    for (const mode of ["close", "remote", "destroy"]) {
        const adapter = new RuntimeAdapter();
        const pending = client.registerAdapterAsync(app, adapter);
        const channel = channels.at(-1);
        channel.hello();
        assert.equal(await pending, true);
        const trace = [];
        adapter.onClose(() => trace.push("close"));
        assert.equal(adapter.taskAsync({ flag: 11 }, reply => trace.push(reply?.payload[0])), true);
        channel.push(Response, channel.frames.at(-1).id);
        const cancelled = adapter.taskAsync({ flag: 12, onTaskId: taskId => adapter.cancel({ taskId }) });
        assert.equal(await cancelled, null);
        assert.equal(adapter.taskAsync({ flag: 13 }, reply => trace.push(reply)), true);
        const promise = adapter.taskAsync({ flag: 14 });
        if (mode === "close") adapter.close();
        if (mode === "remote") channel.closed();
        if (mode === "destroy") client.destroy();
        adapter.close();
        assert.equal(await promise, null);
        assert.deepEqual(trace, [9, null, "close"]);
        assert.equal(adapter.hostInfo(), null);
    }
});

test("相同过滤条件按连接隔离，断连时撤销全部句柄", async t => {
    const { client, channels, app } = await setup(t);
    const a = new RuntimeAdapter(), b = new RuntimeAdapter();
    const calls = [];
    for (const adapter of [a, b]) {
        const pending = client.registerAdapterAsync(app, adapter);
        channels.at(-1).hello();
        assert.ok(await pending);
    }
    const first = a.subscribe(1, () => calls.push("a"));
    const second = b.subscribe(1, () => calls.push("b"));
    assert.equal(b.unsubscribe(first), false);
    channels[0].push(Event, channels[0].frames.at(-1).id);
    a.close();
    assert.equal(a.unsubscribe(first), false);
    channels[1].push(Event, channels[1].frames.at(-1).id);
    assert.ok(b.unsubscribe(second));
    assert.deepEqual(calls, ["a", "b"]);
});
