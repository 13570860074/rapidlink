import assert from "node:assert/strict";
import { execFile, spawn } from "node:child_process";
import { once } from "node:events";
import { existsSync, mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import test from "node:test";
import { promisify } from "node:util";
import { EnvelopeCtrl, EnvelopeType } from "@rapidlink/envelope";
import { ChannelClient } from "@rapidlink/client/advanced";
import { hostUrl, readHostInfo, skipMissing } from "./support.mjs";

const dir = mkdtempSync(join(tmpdir(), "rapidlink-client-lifecycle-"));
process.env.RAPIDLINK_RUNTIME_DIR = dir;
test.after(() => rmSync(dir, { recursive: true, force: true }));

async function startHost(t) {
    if (!existsSync(hostUrl)) {
        return skipMissing(t, "Host not built");
    }
    const host = spawn(process.execPath, ["--input-type=module", "-e", `
        import { runtimeHost as runtime } from ${JSON.stringify(hostUrl)};
        let lastClient;
        runtime.on({
            onOpen(cid) {
                lastClient = cid;
                if (runtime.clientInfo(cid)?.metadata[0] === 1) {
                    for (const flag of [21, 22]) {
                        void runtime.taskAsync({clientId: cid, flag, payload: Uint8Array.of(flag)});
                    }
                }
            },
            onTask(cid, req) {
                if (req.flag === 13) return; // 保持异步请求在途
                if (req.flag === 14) process.exit(0);
                let payload = req.payload;
                if (req.flag === 11 || req.flag === 12) {
                    const reply = runtime.taskSync({
                        clientId: req.flag === 11 ? cid : lastClient,
                        flag: 23, payload: Uint8Array.of(23),
                    });
                    payload = Uint8Array.of(reply?.ctrl ?? 255);
                }
                runtime.reply({clientId: cid, taskId: req.id, seq: req.seq, payload});
            },
        });
        const ok = runtime.init({hostType: "client-lifecycle"});
        console.log(JSON.stringify({ok, port: runtime.hostInfo()?.hostPort}));
        setInterval(() => {}, 1000);
    `], { stdio: ["ignore", "pipe", "inherit"] });
    t.after(() => host.kill());
    const { ok, port } = await readHostInfo(host);
    assert.ok(ok && port);
    return port;
}

/** 同步阻塞会占住测试线程，单独启动 Client 并由外层进程看护。 */
async function runClientCase(t, body, useAdapters = false) {
    const client = new ChannelClient();
    await client.init();
    const native = client.connectManager().readHostRegistryJson() !== null;
    client.destroy();
    if (!native) {
        return skipMissing(t, "Native not built");
    }
    const port = await startHost(t);
    if (!port) {
        return;
    }
    await promisify(execFile)(process.execPath, ["--input-type=module", "-e", `
        import assert from "node:assert/strict";
        import { RuntimeAdapter, RuntimeClient } from "@rapidlink/client";
        import { ChannelClient } from "@rapidlink/client/advanced";
        import { EnvelopeCtrl, EnvelopeType } from "@rapidlink/envelope";
        const port = ${port};
        const client = new ${useAdapters ? "RuntimeClient" : "ChannelClient"}();
        await client.init();
        const request = {type: EnvelopeType.Request, flag: 11};
        ${body}
        client.destroy();
    `], { timeout: 8000, killSignal: "SIGKILL" });
}

test("两个适配器共用原生客户端，跨连接同步反调和内层查询沿用原调用链", t => runClientCase(t, `
    class CadAdapter extends RuntimeAdapter {
        constructor(value) {
            super();
            this.value = value;
        }
        query() {
            return this.sendRequestSync(99, Uint8Array.of(this.value))?.[0];
        }
    }
    const a = new CadAdapter(10), b = new CadAdapter(20);
    const trace = [];
    for (const adapter of [a, b]) {
        adapter.onTask(message => {
            trace.push([adapter.value, adapter.isWaitingSync(), adapter.query()]);
            adapter.reply({ taskId: message.id, seq: message.seq });
        });
        assert.equal(await client.registerAdapterAsync(port, adapter), true);
        assert.ok(adapter.supportsSync() && adapter.isFastChannel());
    }
    assert.equal(a.taskSync({ flag: 11 })?.payload[0], 0);
    assert.equal(a.taskSync({ flag: 12 })?.payload[0], 0);
    assert.deepEqual(trace, [[10, true, 10], [20, true, 20]]);
    assert.equal(a.isWaitingSync(), false);
    a.close();
    assert.equal(a.query(), undefined);
    assert.equal(b.query(), 20);
    assert.equal((await b.taskAsync({ flag: 99, payload: Uint8Array.of(42) })).payload[0], 42);
`, true));

test("宿主在同步等待中退出，先返回同步调用，再通知异步失败和关闭", t => runClientCase(t, `
    const {clientId} = await client.connectChannelAsync(port);
    assert.ok(client.isFastChannel(clientId));
    const trace = [];
    client.onClose(id => trace.push(["close", id, client.isWaitingSync()]));
    assert.ok(client.send(clientId, {...request, flag: 13}, reply => {
        trace.push(["cancel", reply, client.isWaitingSync()]);
    }));
    const pending = client.sendAsync(clientId, {...request, flag: 13});
    assert.equal(client.sendSync(clientId, {...request, flag: 14}), null);
    assert.deepEqual(trace, []);
    assert.equal(await pending, null);
    await new Promise(resolve => setImmediate(resolve));
    assert.deepEqual(trace, [["cancel", null, false], ["close", clientId, false]]);
`));

test("主动关闭先交付已匹配回复，再取消在途请求，最后通知关闭", t => runClientCase(t, `
    const {clientId} = await client.connectChannelAsync(port);
    const trace = [];
    client.onClose(id => trace.push(["close", id]));
    client.onReply((_, reply) => trace.push(["onReply", reply.payload[0]]));
    assert.ok(client.send(clientId, {...request, flag: 99, payload: Uint8Array.of(42)},
        reply => trace.push(["reply", reply?.payload[0]])));
    assert.ok(client.send(clientId, {...request, flag: 99, ctrl: EnvelopeCtrl.ExpectReply, payload: Uint8Array.of(43)}));
    assert.ok(client.send(clientId, {...request, flag: 13}, reply => trace.push(["cancel", reply])));
    assert.ok(client.sendSync(clientId, {...request, flag: 99}));
    assert.deepEqual(trace, []);
    client.closeChannel(clientId);
    client.closeChannel(clientId);
    await new Promise(resolve => setImmediate(resolve));
    assert.deepEqual(trace, [["reply", 42], ["onReply", 43], ["cancel", null], ["close", clientId]]);
`));

test("完成回调内销毁会结算剩余请求，退出旧队列后不会再派发", t => runClientCase(t, `
    const {clientId} = await client.connectChannelAsync(port);
    const trace = [];
    client.onClose(id => trace.push(["close", id]));
    client.onReply(() => trace.push(["unexpected reply"]));
    const echo = {...request, flag: 99, payload: Uint8Array.of(42)};
    let queued;
    assert.ok(client.send(clientId, echo, reply => {
        trace.push(["first", reply?.payload[0]]);
        queued = client.sendAsync(clientId, echo);
        client.destroy();
        trace.push(["destroyed"]);
    }));
    assert.ok(client.send(clientId, echo, reply => trace.push(["second", reply])));
    assert.ok(client.send(clientId, {...echo, ctrl: EnvelopeCtrl.ExpectReply}));
    assert.ok(client.sendSync(clientId, echo));
    await new Promise(resolve => setImmediate(resolve));
    assert.deepEqual(trace, [["first", 42], ["second", null], ["close", clientId], ["destroyed"]]);
    assert.equal(await queued, null);
`));

test("销毁时已匹配和未匹配的专属回调都只结算一次，重启后没有旧回调", t => runClientCase(t, `
    const {clientId} = await client.connectChannelAsync(port);
    const trace = [];
    client.onClose(id => trace.push(["close", id]));
    const echo = {...request, flag: 99, payload: Uint8Array.of(42)};
    assert.ok(client.send(clientId, echo, reply => trace.push(["matched", reply])));
    const matched = client.sendAsync(clientId, echo);
    assert.ok(client.send(clientId, {...request, flag: 13}, reply => trace.push(["pending", reply])));
    const pending = client.sendAsync(clientId, {...request, flag: 13});
    assert.ok(client.sendSync(clientId, echo));
    assert.deepEqual(trace, []);
    client.destroy();
    const expected = [["matched", null], ["pending", null], ["close", clientId]];
    assert.deepEqual(trace, expected);
    await client.init();
    assert.deepEqual(await Promise.all([matched, pending]), [null, null]);
    const next = await client.connectChannelAsync(port);
    assert.equal((await client.sendAsync(next.clientId, echo))?.payload[0], 42);
    assert.deepEqual(trace, expected);
`));

test("首批异步消息保持 FIFO，只有同步反调能在等待中执行", t => runClientCase(t, `
    for (const mode of ["open", "sync", "auto", "fast"]) {
        const frames = [];
        const onTask = client.onTask((id, env) => {
            frames.push([env.flag, client.isWaitingSync(), env.ctrl]);
            if (env.flag === 21) {
                const child = client.sendSync(id, {type: EnvelopeType.Request, flag: 99, payload: Uint8Array.of(9)});
                frames.push([child?.payload[0]]);
            }
            client.send(id, {type: EnvelopeType.Response, id: env.id, seq: env.seq, flag: env.flag});
        });
        let result;
        const onOpen = client.onOpen(id => {
            if (mode === "open") {
                result = client.sendSync(id, request)?.payload;
            }
        });
        const {clientId} = await client.connectChannelAsync(port, {metadata: Uint8Array.of(1)});
        assert.ok(clientId > 0);
        if (mode === "sync") {
            result = client.sendSync(clientId, request)?.payload;
        }
        if (mode === "auto") {
            result = (await client.sendAuto(clientId, request))?.payload;
        }
        if (mode === "fast") {
            result = client.sendRequestSync(clientId, 11, new Uint8Array());
        }
        assert.equal(result?.[0], 0);
        await new Promise(resolve => setImmediate(resolve));
        assert.deepEqual(frames.filter(x => x[0] !== 23), [
            [21, false, EnvelopeCtrl.ExpectReply], [9], [22, false, EnvelopeCtrl.ExpectReply],
        ]);
        assert.deepEqual(frames.filter(x => x[0] === 23), [[23, true, EnvelopeCtrl.ExpectReply]]);
        assert.equal(client.isWaitingSync(), false);
        client.off(onTask);
        client.off(onOpen);
        client.closeChannel(clientId);
    }
`));

test("同线程 A 同步等待时，B 的延迟回复立即返回错误，退出后可以异步回复", t => runClientCase(t, `
    const other = new ChannelClient();
    await other.init();
    const {clientId} = await client.connectChannelAsync(port);
    await other.connectChannelAsync(port);
    const states = [];
    other.onTask(async (cid, env) => {
        states.push([client.isWaitingSync(), other.isWaitingSync()]);
        await new Promise(resolve => setTimeout(resolve, 5));
        other.send(cid, {type: EnvelopeType.Response, id: env.id, seq: env.seq, flag: env.flag});
    });
    const req = {...request, flag: 12};
    const sync = client.sendSync(clientId, req);
    assert.equal(sync.payload[0], EnvelopeCtrl.Error);
    assert.equal(other.isWaitingSync(), false);
    assert.equal((await client.sendAsync(clientId, req)).payload[0], 0);
    assert.deepEqual(states, [[true, true], [false, false]]);
    other.destroy();
`));

test("Native 插件在宿主同步反调期间被强杀，另一连接仍能继续收发", { timeout: 10000 }, async t => {
    const port = await startHost(t);
    if (!port) {
        return;
    }
    const client = new ChannelClient();
    await client.init();
    t.after(() => client.destroy());
    if (client.connectManager().readHostRegistryJson() === null) {
        return skipMissing(t, "Native not built");
    }
    const { clientId } = await client.connectChannelAsync(port);
    assert.ok(client.isFastChannel(clientId));

    const plugin = spawn(process.execPath, ["--input-type=module", "-e", `
        import { ChannelClient } from "@rapidlink/client/advanced";
        const client = new ChannelClient();
        await client.init();
        client.onTask((_id, env) => process.send(env.flag));
        const { clientId } = await client.connectChannelAsync(${port});
        client.refChannel(clientId);
        process.send(client.isFastChannel(clientId));
    `], { stdio: ["ignore", "ignore", "inherit", "ipc"] });
    t.after(() => {
        if (plugin.exitCode === null && plugin.signalCode === null) {
            plugin.kill("SIGKILL");
        }
    });
    const [fast] = await once(plugin, "message");
    assert.equal(fast, true);

    // 请求 12 让宿主同步调用最后接入的插件。等它收到反调再强杀，避免依赖时间窗口。
    const entered = once(plugin, "message");
    const pending = client.sendAsync(clientId, { type: EnvelopeType.Request, flag: 12 });
    const [flag] = await entered;
    assert.equal(flag, 23);
    assert.ok(plugin.kill("SIGKILL"));
    assert.equal((await pending)?.payload[0], 255);
    const echo = await client.sendAsync(clientId, { type: EnvelopeType.Request, flag: 99, payload: Uint8Array.of(42) });
    assert.equal(echo?.payload[0], 42);
});

test("主动关闭回收 Native 连接状态，其他实例不能发送、监听或关闭该连接", {timeout: 8000}, async t => {
    const port = await startHost(t);
    if (!port) {
        return;
    }
    const a = new ChannelClient(), b = new ChannelClient();
    await Promise.all([a.init(), b.init()]);
    t.after(() => { a.destroy(); b.destroy(); });
    if (a.connectManager().readHostRegistryJson() === null) {
        return skipMissing(t, "Native not built");
    }
    const request = { type: EnvelopeType.Request, flag: 99, payload: Uint8Array.of(42) };
    let closed = 0;
    b.onClose(() => closed++);
    for (let i = 0; i < 5; i++) {
        const { clientId } = await b.connectChannelAsync(port);
        assert.ok(clientId);
        assert.equal(a.isFastChannel(clientId), false);
        assert.equal(a.send(clientId, request), 0);
        assert.equal(await a.sendAsync(clientId, request), null);
        assert.equal(a.sendSync(clientId, request), null);
        assert.equal(a.sendRequestSync(clientId, 99, request.payload), null);
        a.connectManager().onMsg(clientId, () => assert.fail("foreign message"));
        a.closeChannel(clientId);
        assert.deepEqual((await b.sendAsync(clientId, request))?.payload, request.payload);
        b.closeChannel(clientId);
        b.closeChannel(clientId);
        assert.equal(closed, i + 1);
    }
    const native = b.connectManager().m_remoteService;
    assert.equal(native.m_clients.size, 0);
    assert.equal(b.connectManager().m_closeHandlers.size, 0);
});

test("onBeforeExpose 内关闭、拒绝或销毁均不暴露失效通道", async t => {
    const port = await startHost(t);
    if (!port) {
        return;
    }
    const client = new ChannelClient();
    await client.init();
    t.after(() => client.destroy());
    const events = [];
    client.onOpen(id => events.push(["open", id]));
    client.onClose(id => events.push(["close", id]));
    for (const before of [
        id => { client.closeChannel(id); return true; },
        () => false,
        () => { throw new Error("rejected"); },
        () => { client.destroy(); return true; },
    ]) {
        assert.deepEqual(await client.connectChannelAsync(port, before), { clientId: 0, app: null });
    }
    assert.deepEqual(events, []);
});

test("并行建连时，其他绑定的派发不能让初始化钩子先于协议登记或快通道状态执行", t => runClientCase(t, `
    // 端口 0 的失败结果会直接排入 Bind 队列，让本轮派发与新完成的握手交错。
    let connecting = true;
    const failures = (async () => {
        for (let n = 0; connecting && n < 2048; n++) {
            const failed = await client.connectChannelAsync(0);
            assert.deepEqual(failed, {clientId: 0, app: null});
        }
    })();
    try {
        const connections = await Promise.all(Array.from({length: 4}, async (_, i) => {
            const payload = Uint8Array.of(i);
            let fast, first;
            const {clientId} = await client.connectChannelAsync(port, id => {
                fast = client.isFastChannel(id);
                first = client.sendAsync(id, {...request, flag: 99, payload});
                return true;
            });
            assert.ok(clientId);
            const reply = await first;
            assert.ok(reply, "初始化钩子中的首个请求应当成功");
            assert.deepEqual(reply.payload, payload);
            assert.equal(fast, true);
            return clientId;
        }));
        assert.equal(new Set(connections).size, 4);
    } finally {
        connecting = false;
        await failures;
    }
`));

test("初始化钩子能收发，拒绝连接时清理已发出的等待", t => runClientCase(t, `
    let result, reply;
    const init = {type: EnvelopeType.Request, flag: 99, payload: Uint8Array.of(4)};
    const rejected = await client.connectChannelAsync(port, id => {
        result = client.sendSync(id, init);
        reply = client.sendAsync(id, init);
        return false;
    });
    assert.equal(rejected.clientId, 0);
    assert.equal(result?.payload[0], 4);
    assert.equal(await reply, null);
    assert.equal(client.taskManager().m_clients.size, 0);
`));

test("首批暂存消息回调中销毁 Runtime 会结束同步等待", t => runClientCase(t, `
    let calls = 0;
    client.onTask(() => {
        calls++;
        client.destroy();
    });
    client.onOpen(cid => client.sendRequestSync(cid, 11, new Uint8Array()));
    const conn = await client.connectChannelAsync(port, {metadata: Uint8Array.of(1)});
    assert.equal(conn.clientId, 0);
    assert.equal(calls, 1);
    assert.equal(client.isWaitingSync(), false);
`));

test("unref 后待回复请求独立保活，回复后释放引用", t => runClientCase(t, `
    const {clientId} = await client.connectChannelAsync(port);
    client.unrefChannel(clientId);
    const req = {type: EnvelopeType.Request, flag: 99, payload: Uint8Array.of(7)};
    const reply = await client.sendAsync(clientId, req);
    assert.equal(reply.payload[0], 7);
    assert.equal(client.connectManager().m_remoteService.m_keepAlive.m_active, false);
    assert.equal(client.taskManager().m_clients.get(clientId).m_keepAlive.m_active, false);
`));
