import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import crypto from "node:crypto";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { browserUrl, hostUrl, readHostInfo, skipMissing } from "./support.mjs";
import { EnvelopeCtrl, EnvelopeType, decodeEnvelope, encodeEnvelope } from "@rapidlink/envelope";

const TEST_RUNTIME_DIR = fs.mkdtempSync(path.join(os.tmpdir(), "rapidlink-sdk-features-"));
process.env.RAPIDLINK_RUNTIME_DIR = TEST_RUNTIME_DIR;

const { RuntimeClient, RuntimeAdapter, RuntimeStreamType, RuntimeEnvelopeCtrl } = await import("@rapidlink/client");
const { ChannelClient, RuntimeClientApplication, EEventState } = await import("@rapidlink/client/advanced");

test.after(() => {
    fs.rmSync(TEST_RUNTIME_DIR, { recursive: true, force: true });
});

test("安装的 Envelope 与 Host 使用相同的消息编号和控制位", async t => {
    if (!fs.existsSync(hostUrl)) {
        skipMissing(t, "host/typescript/dist not built yet");
        return;
    }
    const { RuntimeMessageType, RuntimeEnvelopeCtrl } = await import(hostUrl);
    for (const name of ["Request", "Response", "Stream", "Event", "Cancel"]) {
        assert.equal(EnvelopeType[name], RuntimeMessageType[name], name);
    }
    for (const name of ["None", "Open", "End", "Error", "ExpectReply"]) {
        assert.equal(EnvelopeCtrl[name], RuntimeEnvelopeCtrl[name], name);
    }
});

test("Node 和浏览器主入口只提供客户端生命周期、发现和适配器管理", async () => {
    for (const sdk of [await import("@rapidlink/client"), await import(browserUrl)]) {
        const client = new sdk.RuntimeClient();
        const methods = [];
        for (let proto = Object.getPrototypeOf(client); proto !== Object.prototype; proto = Object.getPrototypeOf(proto)) {
            methods.push(...Object.getOwnPropertyNames(proto).filter(name => name !== "constructor"));
        }
        assert.deepEqual(methods.sort(), [
            "adapters", "destroy", "findAdapter", "init", "off", "onClose", "onOpen",
            "registerAdapter", "registerAdapterAsync", "runHostApps", "runHostAppsAsync",
        ]);
        const { adapters } = sdk.runtimeClient;
        assert.deepEqual(adapters(), []);
        assert.equal(new sdk.RuntimeAdapter().clientId(), 0);
    }
});

const businessFields = ["ctrl", "flag", "id", "payload", "seq", "type"];

async function setupBusinessClient(t) {
    const application = new RuntimeClientApplication();
    const runtime = new RuntimeClient(application);
    const client = new ChannelClient(application);
    const adapter = new RuntimeAdapter();
    await runtime.init();
    t.after(() => runtime.destroy());
    const clientId = 1;
    t.mock.method(client.connectManager(), "bindChannel", (hostPort, cb) => cb(clientId, {
        hostType: "mock", hostPort, envelopeProtoVersion: 1, syncFlag: true,
    }));
    assert.ok(await runtime.registerAdapterAsync(12500, adapter));
    const sent = [];
    const receive = frame => {
        const data = encodeEnvelope({ flag: 0, payload: new Uint8Array(), ...frame });
        assert.ok(data);
        client.eventManager().emit(EEventState.kScriptHostBridge_RecvMsg, clientId, data);
    };
    const response = frame => ({ ...frame, type: EnvelopeType.Response, ctrl: 0, payload: Uint8Array.of(7) });
    t.mock.method(client.connectManager(), "sendMsg", (_, data) => {
        const frame = decodeEnvelope(data.slice());
        sent.push(frame);
        if (frame.ctrl & RuntimeEnvelopeCtrl.ExpectReply) queueMicrotask(() => receive(response(frame)));
        return true;
    });
    t.mock.method(client.connectManager(), "sendSync", (_, data) => {
        const frame = decodeEnvelope(data.slice());
        sent.push(frame);
        return encodeEnvelope(response(frame));
    });
    return { adapter, client, clientId, sent, receive };
}

test("任务入口自动分配 ID 和控制位，同步结果与异步回调只包含业务字段", async t => {
    const { adapter, sent } = await setupBusinessClient(t);
    const { ExpectReply } = RuntimeEnvelopeCtrl;
    assert.equal("Sync" in RuntimeEnvelopeCtrl, false);
    const options = { flag: 10, ctrl: ExpectReply | EnvelopeCtrl.Sync, causalityId: 123n };
    const id = adapter.task(options);
    assert.ok(id > 0);
    assert.equal(sent.at(-1).ctrl, 0);
    assert.notEqual(sent.at(-1).causalityId, 123n);
    const sync = adapter.taskSync(options);
    assert.deepEqual(Object.keys(sync).sort(), businessFields);
    assert.equal(sent.at(-1).ctrl, ExpectReply | EnvelopeCtrl.Sync);
    const done = Promise.withResolvers();
    assert.equal(adapter.taskAsync(options, done.resolve), true);
    const result = await done.promise;
    assert.deepEqual(Object.keys(result).sort(), businessFields);
    assert.equal(result.payload[0], 7);
    assert.equal(new RuntimeAdapter().taskAsync({ flag: 1 }, assert.fail), false);
});

test("taskAsync 立即提供任务 ID，取消后 Promise 以 null 完成", async t => {
    const { adapter, sent } = await setupBusinessClient(t);
    const { ExpectReply } = RuntimeEnvelopeCtrl;
    const options = { flag: 10 };
    let pendingId;
    const pending = adapter.taskAsync({ ...options, onTaskId: value => pendingId = value });
    assert.equal(pendingId, sent.at(-1).id);
    assert.equal(sent.at(-1).ctrl, ExpectReply);
    assert.equal(adapter.cancel({ taskId: pendingId }), true);
    assert.equal(await pending, null);
    assert.equal(sent.at(-1).type, EnvelopeType.Cancel);
});

test("等待入口拒绝取消帧，不影响在途请求", async t => {
    const { adapter, client, clientId, sent } = await setupBusinessClient(t);
    const pending = adapter.taskAsync({ flag: 10 });
    const id = sent[0].id;
    const cancel = { type: EnvelopeType.Cancel, id };
    assert.equal(client.sendSync(clientId, cancel), null);
    assert.equal(client.send(clientId, cancel, assert.fail), 0);
    const asyncResult = client.sendAsync(clientId, cancel);
    const autoResult = client.sendAuto(clientId, cancel);
    assert.equal(await asyncResult, null);
    assert.equal(await autoResult, null);
    assert.equal(sent.length, 1);
    assert.equal((await pending).id, id);
});

test("JS 通过等待入口回复时只发送一次，不创建新等待或消耗其他请求", async t => {
    const { adapter, client, clientId, sent, receive } = await setupBusinessClient(t);
    adapter.onTask(() => {});
    const response = { type: EnvelopeType.Response, id: 2 };
    receive({ type: EnvelopeType.Request, id: 2, ctrl: EnvelopeCtrl.ExpectReply, flag: 5, payload: Uint8Array.of(1) });
    assert.equal(client.send(clientId, response, assert.fail), 0);
    assert.equal(sent.length, 0);
    assert.equal(await client.sendAsync(clientId, response), null);
    assert.equal(client.sendSync(clientId, response), null);
    assert.equal(await client.sendAuto(clientId, { ...response, id: 4 }), null);
    assert.equal(sent.length, 1);
    assert.equal(sent[0].type, EnvelopeType.Response);
    assert.equal(sent[0].ctrl, RuntimeEnvelopeCtrl.None);
    assert.equal(adapter.reply({ taskId: 2 }), false);
});

test("流只在 Open 时分配 ID，后续帧沿用该 ID 并分配序号", async t => {
    const { adapter, client, clientId, sent } = await setupBusinessClient(t);
    const { Open, End, ExpectReply } = RuntimeEnvelopeCtrl;
    assert.equal(client.send(clientId, { type: EnvelopeType.Stream, ctrl: End }), 0);
    assert.equal(adapter.stream({}), 0);
    const invalid = { taskId: 3, type: ExpectReply };
    const count = sent.length;
    assert.equal(adapter.stream(invalid), 0);
    assert.equal(adapter.streamSync(invalid), null);
    assert.equal(await adapter.streamAsync(invalid), null);
    assert.equal(adapter.streamAsync(invalid, assert.fail), false);
    assert.equal(sent.length, count);
    const taskId = adapter.stream({ type: RuntimeStreamType.Open, flag: 25 });
    assert.equal(sent.at(-1).ctrl, Open);
    const frame = await adapter.streamAsync({ taskId });
    assert.equal(frame.id, taskId);
    assert.ok(frame.seq > 0);
    assert.equal(adapter.streamSync({ taskId, type: RuntimeStreamType.End }).id, taskId);
    assert.equal(sent.at(-1).ctrl, End | ExpectReply | EnvelopeCtrl.Sync);
});

test("订阅、触发和退订共用事件 ID", async t => {
    const { adapter, client, clientId, sent } = await setupBusinessClient(t);
    const { Open, End } = RuntimeEnvelopeCtrl;
    assert.equal(client.send(clientId, { type: EnvelopeType.Event }), 0);
    const eventId = adapter.subscribe({ flag: 77 });
    assert.equal(sent.at(-1).type, EnvelopeType.Event);
    assert.equal(sent.at(-1).ctrl, Open);
    assert.ok(adapter.event({ eventId }));
    assert.equal((await adapter.eventAsync({ eventId })).id, eventId);
    assert.equal(adapter.eventSync({ eventId }).id, eventId);
    assert.ok(adapter.unsubscribe({ eventId }));
    assert.equal(sent.at(-1).ctrl, End);
});

test("同步入站帧隐藏协议字段，错误回复按 ID 和 seq 精确匹配并保留调用链", async t => {
    const { adapter, sent, receive } = await setupBusinessClient(t);
    const { ExpectReply, Error: Err } = RuntimeEnvelopeCtrl;
    const incoming = { id: 2, type: EnvelopeType.Stream, seq: 6, flag: 55, payload: Uint8Array.of(3),
        ctrl: ExpectReply | EnvelopeCtrl.Sync, causalityId: 0xfedcba9876543210n, reserved: 123n };
    let delivery;
    adapter.onStream(message => { delivery = message; });
    receive(incoming);
    assert.deepEqual(Object.keys(delivery).sort(), businessFields);
    assert.equal(delivery.ctrl, ExpectReply);
    const reply = { taskId: delivery.id, seq: delivery.seq };
    assert.equal(adapter.reply({ ...reply, seq: 0 }), false);
    assert.equal(adapter.replyError(reply), true);
    assert.equal(adapter.reply(reply), false);
    const error = sent.at(-1);
    assert.equal(error.ctrl, Err);
    assert.equal(error.seq, incoming.seq);
    assert.equal(error.causalityId, incoming.causalityId);
    assert.equal(error.reserved, 0n);
});

test("同步入口共用 64 层上限，拒绝超深请求后仍能回复并再次调用", async t => {
    const client = new ChannelClient();
    await client.init();
    t.after(() => client.destroy());
    const cid = 1;
    client.taskManager().prepareClient(cid, 1, true);
    const request = { type: EnvelopeType.Request, flag: 42 };
    const payload = Uint8Array.of(7);
    let sent = 0;
    t.mock.method(client.connectManager(), "sendSync", (_id, bytes) => {
        const frame = decodeEnvelope(bytes);
        sent++;
        if (sent < 64) {
            const reply = sent % 2 ? client.sendRequestSync(cid, 42, payload) : client.sendSync(cid, request)?.payload;
            assert.deepEqual(reply, payload);
        } else if (sent === 64) {
            assert.equal(client.sendSync(cid, request), null);
            assert.equal(client.sendRequestSync(cid, 42, payload), null);
            assert.equal(client.isWaitingSync(), true);
        }
        return encodeEnvelope({ ...frame, type: EnvelopeType.Response, ctrl: 0, payload });
    });
    assert.deepEqual(client.sendSync(cid, request)?.payload, payload);
    assert.equal(sent, 64);
    assert.equal(client.isWaitingSync(), false);
    assert.deepEqual(client.sendSync(cid, request)?.payload, payload);
    assert.equal(sent, 65);
});

test("同键事件取消后再次派发，旧异步回调的异常不能代替新事件回复", async t => {
    const client = new ChannelClient();
    await client.init();
    t.after(() => client.destroy());
    const events = client.application().eventManager();
    const replies = [];
    t.mock.method(client.connectManager(), "sendMsg", (_cid, data) => {
        replies.push(decodeEnvelope(data.slice()));
        return true;
    });
    const cid = 1;
    const key = { id: 2, seq: 4, flag: 42, payload: new Uint8Array() };
    const event = encodeEnvelope({ ...key, type: EnvelopeType.Event, ctrl: EnvelopeCtrl.ExpectReply });
    const receive = data => events.emit(EEventState.kScriptHostBridge_RecvMsg, cid, data);
    client.taskManager().prepareClient(cid, 1);
    events.emit(EEventState.kScriptHostBridge_Open, cid, 1);
    const earlier = Promise.withResolvers();
    let calls = 0;
    client.onEvent(() => {
        if (++calls === 1) return earlier.promise;
    });
    receive(event);
    receive(encodeEnvelope({ ...key, type: EnvelopeType.Cancel }));
    receive(event);
    earlier.reject(new Error("earlier event"));
    await Promise.resolve();
    assert.equal(replies.length, 0);
    receive(event);
    assert.equal(calls, 2, "同一等待中的事件只派发一次");
    const reply = { ...key, type: EnvelopeType.Response, payload: Uint8Array.of(7) };
    assert.equal(client.send(cid, reply), key.id);
    assert.equal(client.send(cid, reply), 0);
    assert.equal(replies.length, 1);
    assert.equal(replies[0].ctrl, EnvelopeCtrl.None);
    assert.deepEqual(replies[0].payload, reply.payload);
});

function startChildHost() {
    const childCode = `
        const { runtimeHost: runtime } = await import(${JSON.stringify(hostUrl)});
        const encoder = new TextEncoder();
        const decoder = new TextDecoder("utf-8");
        const openSnapshots = new Map();
        const closeSnapshots = new Map();
        let clientsDuringClose = null;
        let nestedErrorFromClient = null;

        function serializeClientInfo(info) {
            if (!info) return null;
            return { ...info, metadata: Array.from(info.metadata) };
        }

        let openPushResults = [];
        let openSyncResult = null;
        let lastHostTaskId = 0;
        let duplicateReplyResult = null;

        runtime.on({
            onOpen: (cid) => {
                const info = runtime.clientInfo(cid);
                openSnapshots.set(cid, serializeClientInfo(info));
                if (info && decoder.decode(info.metadata) === "plugin-open-push") {
                    for (let i = 0; i < 6; i++) {
                        runtime.taskAsync({
                            clientId: cid,
                            flag: 0x5100 + i,
                            payload: encoder.encode("open-" + i),
                        }).then((rep) => {
                            openPushResults.push(rep ? decoder.decode(rep.payload) : null);
                        });
                    }
                    const srep = runtime.taskSync({
                        clientId: cid,
                        flag: 0x5200,
                        payload: encoder.encode("open-sync"),
                    });
                    openSyncResult = srep ? decoder.decode(srep.payload) : null;
                }
            },
            onClose: (cid) => {
                // onClose 内仍须能查到刚断开的客户端身份，而 listClients() 已不再包含它
                closeSnapshots.set(cid, serializeClientInfo(runtime.clientInfo(cid)));
                clientsDuringClose = runtime.listClients().length;
            },
            onTask: async (cid, env) => {
                if (env.flag === 0x3001) {
                    const r1 = runtime.replyError({
                        clientId: cid,
                        taskId: env.id,
                        seq: env.seq,
                        payload: encoder.encode("explicit host error"),
                    });
                    const r2 = runtime.reply({
                        clientId: cid,
                        taskId: env.id,
                        seq: env.seq,
                        payload: encoder.encode("duplicate"),
                    });
                    duplicateReplyResult = [r1, r2];
                    return;
                }
                if (env.flag === 0x3002) {
                    throw new Error("host exploded");
                }
                if (env.flag === 0x3005) {
                    await new Promise((r) => setTimeout(r, 15));
                    throw new Error("host async exploded");
                }
                if (env.flag === 0x3006) {
                    const rep = await runtime.taskAsync({
                        clientId: cid,
                        flag: 0x4005,
                        payload: encoder.encode("ask-async-plugin"),
                        onTaskId: (tid) => { lastHostTaskId = tid; },
                    });
                    runtime.reply({
                        clientId: cid,
                        taskId: env.id,
                        seq: env.seq,
                        payload: encoder.encode(JSON.stringify({
                            ctrl: rep?.ctrl ?? 0,
                            text: rep ? decoder.decode(rep.payload) : "null",
                            taskId: lastHostTaskId,
                        })),
                    });
                    return;
                }
                if (env.flag === 0x3003) {
                    // 反向同步回调插件，触发插件 onTask 抛异常，验证不互等并自动收到 ERROR 回复
                    const innerReply = runtime.taskSync({
                        clientId: cid,
                        flag: 0x4001,
                        payload: encoder.encode("ping-plugin"),
                    });
                    nestedErrorFromClient = innerReply
                        ? {
                            ctrl: innerReply.ctrl,
                            text: decoder.decode(innerReply.payload),
                        }
                        : null;
                    runtime.reply({
                        clientId: cid,
                        taskId: env.id,
                        seq: env.seq,
                        payload: encoder.encode("outer-recovered"),
                    });
                    return;
                }
                if (env.flag === 0x3007) {
                    // 原样回显 flag + payload（供 P0-2 多实例交错测试校验）
                    const out = new Uint8Array(4 + env.payload.byteLength);
                    new DataView(out.buffer).setUint32(0, env.flag, true);
                    out.set(env.payload, 4);
                    runtime.reply({ clientId: cid, taskId: env.id, seq: env.seq, payload: out });
                    return;
                }
                if (env.flag === 0x3008 || env.flag === 0x3009) {
                    const out = new Uint8Array(4 + env.payload.byteLength);
                    new DataView(out.buffer).setUint32(0, env.flag, true);
                    out.set(env.payload, 4);
                    runtime.reply({ clientId: cid, taskId: env.id, seq: env.seq, payload: out });
                    return;
                }
                if (env.flag === 0x300A) {
                    // 超过 64 KiB 的溢出回复
                    const big = new Uint8Array(96 * 1024);
                    big.fill(env.payload[0] ?? 0x55);
                    runtime.reply({ clientId: cid, taskId: env.id, seq: env.seq, payload: big });
                    return;
                }
                if (env.flag === 0x3010) {
                    const targetId = new DataView(env.payload.buffer, env.payload.byteOffset, 4).getUint32(0, true);
                    const state = {
                        openSnapshots: Object.fromEntries(openSnapshots),
                        closeSnapshots: Object.fromEntries(closeSnapshots),
                        clientsDuringClose,
                        nestedErrorFromClient,
                        duplicateReplyResult,
                        openPushResults,
                        openSyncResult,
                        currentClients: runtime.listClients().map(serializeClientInfo),
                        targetInfoNow: serializeClientInfo(runtime.clientInfo(targetId)),
                    };
                    runtime.reply({
                        clientId: cid,
                        taskId: env.id,
                        seq: env.seq,
                        payload: encoder.encode(JSON.stringify(state)),
                    });
                    return;
                }
                runtime.reply({
                    clientId: cid,
                    taskId: env.id,
                    seq: env.seq,
                    payload: env.payload,
                });
            },
        });

        const ok = runtime.init({ hostType: "sdk-features-host" });
        process.stdout.write(JSON.stringify({ ok, port: runtime.hostInfo()?.hostPort ?? 0 }) + "\\n");
        setInterval(() => {}, 1000);
    `;

    return spawn(process.execPath, ["--input-type=module", "-e", childCode], {
        env: { ...process.env, RAPIDLINK_RUNTIME_DIR: TEST_RUNTIME_DIR },
        stdio: ["ignore", "pipe", "inherit"],
    });
}

test(
    "跨进程客户端握手身份（onOpen/onClose/listClients）、ENVELOPE_CTRL_ERROR 错误回复与双向嵌套异常自动兜底",
    { timeout: 30000 },
    async (t) => {
        if (!fs.existsSync(hostUrl)) {
            skipMissing(t, "host/typescript/dist not built yet");
            return;
        }

        const childHost = startChildHost();
        const clientA = new ChannelClient();
        const clientB = new ChannelClient();
        const decoder = new TextDecoder("utf-8");
        const encoder = new TextEncoder();

        try {
            const hostInfo = await readHostInfo(childHost);
            assert.equal(hostInfo.ok, true);
            assert.ok(hostInfo.port > 0);

            await clientA.init();
            await clientB.init();

            const binMeta = new Uint8Array([0x00, 0xaa, 0xbb, 0xff]);
            const connA = await clientA.connectChannelAsync(hostInfo.port, {
                metadata: JSON.stringify({ role: "mesh" }),
            });
            const connB = await clientB.connectChannelAsync(hostInfo.port, {
                metadata: binMeta,
            });
            assert.ok(connA.clientId > 0);
            assert.ok(connB.clientId > 0);
            assert.equal(clientA.isFastChannel(connA.clientId), true);
            assert.equal(clientB.isFastChannel(connB.clientId), true);

            clientA.onTask((_cid, env) => {
                if (env.flag === 0x4001) {
                    throw new Error("plugin nested boom");
                }
            });

            // 1. 宿主显式 replyError：sendAsync 拿到 Error 控制位，sendRequestSync 直接抛 Error
            //    同时验证省略 ctrl 时 sendAsync 自动补齐 ExpectReply
            const asyncErr = await clientA.sendAsync(connA.clientId, {
                type: EnvelopeType.Request,
                flag: 0x3001,
                payload: new Uint8Array([1]),
            });
            assert.ok(asyncErr !== null);
            assert.notEqual(asyncErr.ctrl & EnvelopeCtrl.Error, 0);
            assert.equal(decoder.decode(asyncErr.payload), "explicit host error");

            assert.throws(
                () => clientA.sendRequestSync(connA.clientId, 0x3001, new Uint8Array([1])),
                /explicit host error/,
            );

            // 2. 宿主 onTask 同步/异步抛异常均自动回传 ERROR，不挂起
            assert.throws(
                () => clientA.sendRequestSync(connA.clientId, 0x3002, new Uint8Array([2])),
                /host exploded/,
            );
            const asyncThrowReply = await clientA.sendAsync(connA.clientId, {
                type: EnvelopeType.Request,
                flag: 0x3005,
                payload: new Uint8Array([5]),
            });
            assert.ok(asyncThrowReply !== null);
            assert.notEqual(asyncThrowReply.ctrl & EnvelopeCtrl.Error, 0);
            assert.match(decoder.decode(asyncThrowReply.payload), /host async exploded/);

            // 插件侧 async onTask 抛错自动回传 ERROR + Host onTaskId 返回偶数 taskId
            clientA.onTask(async (_cid, env) => {
                if (env.flag === 0x4005) {
                    await new Promise((r) => setTimeout(r, 10));
                    throw new Error("plugin async boom");
                }
            });
            const pluginAsyncErrRes = await clientA.sendAsync(connA.clientId, {
                type: EnvelopeType.Request,
                flag: 0x3006,
                payload: new Uint8Array([6]),
            });
            assert.ok(pluginAsyncErrRes !== null);
            const pluginAsyncErr = JSON.parse(decoder.decode(pluginAsyncErrRes.payload));
            assert.notEqual(pluginAsyncErr.ctrl & EnvelopeCtrl.Error, 0);
            assert.match(pluginAsyncErr.text, /plugin async boom/);
            assert.ok(pluginAsyncErr.taskId > 0 && pluginAsyncErr.taskId % 2 === 0);

            // P0-2: 同进程两实例 A、B 交错调用 sendRequestSync（含 > 64 KiB 溢出）与销毁 B 后 A 继续调用
            // sendRequestSync 返回复用缓冲区的借用视图，按顺序校验（同时验证 B 不覆盖 A 的视图）
            const rA1 = clientA.sendRequestSync(connA.clientId, 0x3008, new Uint8Array([11]));
            assert.equal(new DataView(rA1.buffer, rA1.byteOffset, 4).getUint32(0, true), 0x3008);
            assert.equal(rA1[4], 11);
            const rB1 = clientB.sendRequestSync(connB.clientId, 0x3009, new Uint8Array([22]));
            assert.equal(new DataView(rB1.buffer, rB1.byteOffset, 4).getUint32(0, true), 0x3009);
            assert.equal(rB1[4], 22);
            // B 写入后 A 的借用视图内容仍未被串写
            assert.equal(new DataView(rA1.buffer, rA1.byteOffset, 4).getUint32(0, true), 0x3008);
            assert.equal(rA1[4], 11);
            const rB2 = clientB.sendRequestSync(connB.clientId, 0x3009, new Uint8Array([23]));
            assert.equal(new DataView(rB2.buffer, rB2.byteOffset, 4).getUint32(0, true), 0x3009);
            assert.equal(rB2[4], 23);
            const rA2 = clientA.sendRequestSync(connA.clientId, 0x3008, new Uint8Array([12]));
            assert.equal(new DataView(rA2.buffer, rA2.byteOffset, 4).getUint32(0, true), 0x3008);
            assert.equal(rA2[4], 12);

            const bigA = clientA.sendRequestSync(connA.clientId, 0x300A, new Uint8Array([0x33]));
            const bigB = clientB.sendRequestSync(connB.clientId, 0x300A, new Uint8Array([0x44]));
            assert.equal(bigA.byteLength, 96 * 1024);
            assert.equal(bigA[0], 0x33);
            assert.equal(bigB.byteLength, 96 * 1024);
            assert.equal(bigB[0], 0x44);

            // 3. 嵌套同步回调内插件抛异常不互等，双方自动恢复
            const outer = clientA.sendRequestSync(connA.clientId, 0x3003, encoder.encode("start"));
            assert.ok(outer !== null);
            assert.equal(decoder.decode(outer), "outer-recovered");

            // 恢复后通道仍可正常收发
            const echo = clientA.sendRequestSync(connA.clientId, 0x3099, encoder.encode("ok-after-error"));
            assert.ok(echo !== null);
            assert.equal(decoder.decode(echo), "ok-after-error");

            // 4. 关闭 clientB，等宿主处理完毕后查询宿主记录状态；验证销毁 B 不影响 A 的注册同步缓冲槽
            const queryArg = new Uint8Array(4);
            new DataView(queryArg.buffer).setUint32(0, connB.clientId, true);

            const beforeClose = JSON.parse(decoder.decode(clientA.sendRequestSync(connA.clientId, 0x3010, queryArg)));
            assert.deepEqual(beforeClose.duplicateReplyResult, [true, false]);
            assert.equal(beforeClose.currentClients.length, 2);
            const openA = beforeClose.currentClients.find(c => decoder.decode(new Uint8Array(c.metadata)) === '{"role":"mesh"}');
            const openB = beforeClose.currentClients.find(c => Buffer.from(c.metadata).equals(binMeta));
            assert.ok(openA && openB);
            assert.notEqual(openA.clientId, openB.clientId);
            for (const snapshot of [openA, openB]) {
                assert.deepEqual(Object.keys(snapshot).sort(), ["clientId", "envelopeProtoVersion", "metadata", "processId"]);
                assert.deepEqual(beforeClose.openSnapshots[snapshot.clientId], snapshot);
            }
            assert.equal(openA.processId, process.pid);
            assert.equal(decoder.decode(new Uint8Array(openA.metadata)), '{"role":"mesh"}');
            assert.equal(openB.processId, process.pid);
            assert.deepEqual(openB.metadata, [0x00, 0xaa, 0xbb, 0xff]);
            assert.ok(beforeClose.nestedErrorFromClient !== null);
            assert.notEqual(beforeClose.nestedErrorFromClient.ctrl & EnvelopeCtrl.Error, 0);
            assert.match(beforeClose.nestedErrorFromClient.text, /plugin nested boom/);

            // 记录宿主侧分配给 B 的真实 clientId
            const hostSideBId = openB.clientId;
            new DataView(queryArg.buffer).setUint32(0, hostSideBId, true);

            clientB.destroy();
            await new Promise((resolve) => setTimeout(resolve, 150));

            // B 销毁后 A 的预注册同步槽位仍独立有效
            const rAAfterB = clientA.sendRequestSync(connA.clientId, 0x3008, new Uint8Array([99]));
            assert.equal(new DataView(rAAfterB.buffer, rAAfterB.byteOffset, 4).getUint32(0, true), 0x3008);
            assert.equal(rAAfterB[4], 99);

            const afterClose = JSON.parse(decoder.decode(clientA.sendRequestSync(connA.clientId, 0x3010, queryArg)));
            assert.equal(afterClose.currentClients.length, 1);
            assert.equal(afterClose.targetInfoNow, null);
            assert.equal(afterClose.clientsDuringClose, 1);
            const closedSnapB = afterClose.closeSnapshots[String(hostSideBId)];
            assert.ok(closedSnapB, "clientInfo must be readable inside onClose");
            assert.deepEqual(closedSnapB, openB);

            // P0-3: 连接前挂好监听，宿主在 onOpen 内立即发出 6 个 taskAsync 和 1 个 taskSync 均不得丢失
            const clientC = new ChannelClient();
            await clientC.init();
            let dupClientReply = null;
            clientC.onTask((cid, env) => {
                if (env.flag >= 0x5100 && env.flag < 0x5106) {
                    const first = clientC.send(cid, {
                        type: EnvelopeType.Response,
                        id: env.id,
                        seq: env.seq,
                        flag: env.flag,
                        payload: encoder.encode("ack-" + decoder.decode(env.payload)),
                    });
                    const second = clientC.send(cid, {
                        type: EnvelopeType.Response,
                        id: env.id,
                        seq: env.seq,
                        flag: env.flag,
                        payload: encoder.encode("dup"),
                    });
                    dupClientReply = [first > 0, second === 0];
                } else if (env.flag === 0x5200) {
                    clientC.send(cid, {
                        type: EnvelopeType.Response,
                        id: env.id,
                        seq: env.seq,
                        flag: env.flag,
                        payload: encoder.encode("sync-ack-" + decoder.decode(env.payload)),
                    });
                }
            });
            const connC = await clientC.connectChannelAsync(hostInfo.port, {
                metadata: "plugin-open-push",
            });
            assert.ok(connC.clientId > 0);
            await new Promise((resolve) => setTimeout(resolve, 150));
            const openCheck = JSON.parse(decoder.decode(clientA.sendRequestSync(connA.clientId, 0x3010, queryArg)));
            assert.equal(openCheck.openPushResults.length, 6);
            assert.deepEqual(
                openCheck.openPushResults.slice().sort(),
                ["ack-open-0", "ack-open-1", "ack-open-2", "ack-open-3", "ack-open-4", "ack-open-5"],
            );
            assert.equal(openCheck.openSyncResult, "sync-ack-open-sync");
            assert.deepEqual(dupClientReply, [true, true]);
            clientC.destroy();
        } finally {
            clientA.destroy();
            clientB.destroy();
            if (childHost.exitCode === null && childHost.signalCode === null) {
                childHost.kill("SIGKILL");
            }
        }
    },
);

test(
    "P0-1: 宿主延迟返回 CreateFastChannel 回复（客户端已回退 WS）不串入首条业务请求 id=1",
    { timeout: 15000 },
    async () => {
        const enc = new TextEncoder();
        const dec = new TextDecoder("utf-8");
        let savedFastChannelReqId = 0;
        let receivedCloseFastChannel = false;
        let activeSocket = null;

        function encodeWsBinaryFrame(payload) {
            const len = payload.length;
            let header;
            if (len < 126) {
                header = Buffer.from([0x82, len]);
            } else if (len < 65536) {
                header = Buffer.alloc(4);
                header[0] = 0x82;
                header[1] = 126;
                header.writeUInt16BE(len, 2);
            } else {
                header = Buffer.alloc(10);
                header[0] = 0x82;
                header[1] = 127;
                header.writeBigUInt64BE(BigInt(len), 2);
            }
            return Buffer.concat([header, Buffer.from(payload)]);
        }

        function createWsParser(onBinary) {
            let buf = Buffer.alloc(0);
            return (chunk) => {
                buf = Buffer.concat([buf, chunk]);
                while (buf.length >= 2) {
                    const b0 = buf[0];
                    const b1 = buf[1];
                    const opcode = b0 & 0x0f;
                    const masked = (b1 & 0x80) !== 0;
                    let len = b1 & 0x7f;
                    let offset = 2;
                    if (len === 126) {
                        if (buf.length < 4) return;
                        len = buf.readUInt16BE(2);
                        offset = 4;
                    } else if (len === 127) {
                        if (buf.length < 10) return;
                        len = Number(buf.readBigUInt64BE(2));
                        offset = 10;
                    }
                    const maskLen = masked ? 4 : 0;
                    if (buf.length < offset + maskLen + len) return;
                    const payload = Buffer.from(buf.subarray(offset + maskLen, offset + maskLen + len));
                    if (masked) {
                        const mask = buf.subarray(offset, offset + 4);
                        for (let i = 0; i < payload.length; i++) payload[i] ^= mask[i & 3];
                    }
                    buf = buf.subarray(offset + maskLen + len);
                    if (opcode === 0x02) onBinary(new Uint8Array(payload));
                }
            };
        }

        const server = http.createServer();
        server.on("upgrade", (req, socket) => {
            activeSocket = socket;
            socket.on("error", () => {});
            const key = req.headers["sec-websocket-key"];
            const accept = crypto
                .createHash("sha1")
                .update(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11")
                .digest("base64");
            socket.write(
                "HTTP/1.1 101 Switching Protocols\r\n" +
                "Upgrade: websocket\r\n" +
                "Connection: Upgrade\r\n" +
                `Sec-WebSocket-Accept: ${accept}\r\n\r\n`,
            );

            const sendEnvelope = (env) => {
                const bytes = encodeEnvelope(env);
                if (bytes && !socket.destroyed) socket.write(encodeWsBinaryFrame(bytes));
            };

            const initPayload = enc.encode(JSON.stringify({
                protocol: "rapidlink",
                version: 1,
                hostPort: server.address().port,
                processId: process.pid,
                envelopeProtoVersion: 1,
                clientId: 1,
                hostType: "delayed-upgrade-host",
            }));
            sendEnvelope({ version: 1, type: EnvelopeType.Request, ctrl: 0, id: 0, seq: 0, flag: 0xFFFF0001, payload: initPayload });

            socket.on("data", createWsParser((raw) => {
                const env = decodeEnvelope(raw);
                if (!env) return;
                if (env.flag === 0xFFFF0005) {
                    // 记录 CreateFastChannel 请求 ID，不回复让客户端超时回退到 WebSocket
                    savedFastChannelReqId = env.id;
                    return;
                }
                if (env.flag === 0xFFFF0006) {
                    receivedCloseFastChannel = true;
                    return;
                }
                if (env.flag === 0x7777) {
                    // 先塞入迟到的 CreateFastChannel 回复（模拟恰好在首条业务请求返回前到达）
                    if (savedFastChannelReqId !== 0) {
                        const latePayload = enc.encode(JSON.stringify({ stateCode: 0, channelName: "late-shm" }));
                        sendEnvelope({
                            version: 1,
                            type: EnvelopeType.Response,
                            ctrl: 0,
                            id: savedFastChannelReqId,
                            seq: 0,
                            flag: 0xFFFF0005,
                            payload: latePayload,
                        });
                        savedFastChannelReqId = 0;
                    }
                    sendEnvelope({
                        version: 1,
                        type: EnvelopeType.Response,
                        ctrl: 0,
                        id: env.id,
                        seq: env.seq,
                        flag: env.flag,
                        payload: enc.encode("real-business-reply:" + dec.decode(env.payload)),
                    });
                }
            }));
        });

        await new Promise((resolve) => server.listen(0, "127.0.0.1", resolve));
        const client = new ChannelClient();
        try {
            await client.init();
            const conn = await client.connectChannelAsync(server.address().port);
            assert.ok(conn.clientId > 0);
            assert.equal(client.isFastChannel(conn.clientId), false);

            // 首条业务请求 id 必为 1
            const rep = await client.sendAsync(conn.clientId, {
                type: EnvelopeType.Request,
                flag: 0x7777,
                payload: enc.encode("first"),
            });
            assert.ok(rep !== null);
            assert.equal(dec.decode(rep.payload), "real-business-reply:first");
            await new Promise((r) => setTimeout(r, 50));
            assert.equal(receivedCloseFastChannel, true);
        } finally {
            client.destroy();
            activeSocket?.destroy();
            await new Promise((resolve) => server.close(resolve));
        }
    },
);

test(
    "状态机边界：显式/自动 ID 隔离、非法高位/偶数 ID 前置拒绝、快通道 sendAuto/sendSync(RESPONSE) 不挂起、超限回复回退错误与取消撤销回复资格",
    { timeout: 30000 },
    async (t) => {
        if (!fs.existsSync(hostUrl)) {
            skipMissing(t, "host/typescript/dist not built yet");
            return;
        }

        const childCode = `
            const { runtimeHost: runtime } = await import(${JSON.stringify(hostUrl)});
            const enc = new TextEncoder();
            const dec = new TextDecoder("utf-8");
            const deferred = new Map();
            let autoRespText = null;
            let syncRespText = null;
            let oversizedFallbackErr = null;

            runtime.on({
                onTask: (cid, env) => {
                    if (env.flag === 0x6001) {
                        // 暂缓回复显式 id=1 的请求，等客户端取消后再迟到回复
                        deferred.set(env.id, { cid, id: env.id, seq: env.seq, val: dec.decode(env.payload) });
                        return;
                    }
                    if (env.flag === 0x6002) {
                        // 先回传新请求的结果，并故意补发已取消请求的迟到回复（应被撤销或丢弃）
                        const val = dec.decode(env.payload);
                        for (const old of deferred.values()) {
                            runtime.reply({ clientId: old.cid, taskId: old.id, seq: old.seq, payload: enc.encode("stale:" + old.val) });
                        }
                        deferred.clear();
                        runtime.reply({ clientId: cid, taskId: env.id, seq: env.seq, payload: enc.encode("fresh:" + val) });
                        return;
                    }
                    if (env.flag === 0x6003) {
                        const r = runtime.taskSync({ clientId: cid, flag: 0x6101, payload: enc.encode("via-sendAuto") });
                        autoRespText = r ? dec.decode(r.payload) : null;
                        runtime.reply({ clientId: cid, taskId: env.id, seq: env.seq, payload: enc.encode(autoRespText ?? "null") });
                        return;
                    }
                    if (env.flag === 0x6004) {
                        const r = runtime.taskSync({ clientId: cid, flag: 0x6102, payload: enc.encode("via-sendSync") });
                        syncRespText = r ? dec.decode(r.payload) : null;
                        runtime.reply({ clientId: cid, taskId: env.id, seq: env.seq, payload: enc.encode(syncRespText ?? "null") });
                        return;
                    }
                    if (env.flag === 0x6005) {
                        const r = runtime.taskSync({ clientId: cid, flag: 0x6103, payload: enc.encode("need-big") });
                        oversizedFallbackErr = r ? { ctrl: r.ctrl, text: dec.decode(r.payload) } : null;
                        runtime.reply({
                            clientId: cid,
                            taskId: env.id,
                            seq: env.seq,
                            payload: enc.encode(JSON.stringify(oversizedFallbackErr)),
                        });
                        return;
                    }
                    runtime.reply({ clientId: cid, taskId: env.id, seq: env.seq, payload: env.payload });
                },
            });
            const ok = runtime.init({ hostType: "edge-cases-host" });
            process.stdout.write(JSON.stringify({ ok, port: runtime.hostInfo()?.hostPort ?? 0 }) + "\\n");
            setInterval(() => {}, 1000);
        `;

        const childHost = spawn(process.execPath, ["--input-type=module", "-e", childCode], {
            env: { ...process.env, RAPIDLINK_RUNTIME_DIR: TEST_RUNTIME_DIR },
            stdio: ["ignore", "pipe", "inherit"],
        });
        const client = new ChannelClient();
        const enc = new TextEncoder();
        const dec = new TextDecoder("utf-8");

        try {
            const hostInfo = await readHostInfo(childHost);
            assert.equal(hostInfo.ok, true);
            await client.init();
            const conn = await client.connectChannelAsync(hostInfo.port);
            assert.ok(conn.clientId > 0);
            assert.equal(client.isFastChannel(conn.clientId), true);

            // 1. 非法高位 ID (2^52 + 11) 与偶数 ID (2) 前置拒绝
            const highId = Number(0x0010000000000000n + 11n);
            assert.equal(await client.sendAsync(conn.clientId, {
                type: EnvelopeType.Request,
                id: highId,
                flag: 0x6099,
                payload: enc.encode("bad-high"),
            }), null);
            assert.equal(await client.sendAsync(conn.clientId, {
                type: EnvelopeType.Request,
                id: 2,
                flag: 0x6099,
                payload: enc.encode("bad-even"),
            }), null);

            // 2. 显式 id=1 取消后，下一条省略 id 的自动请求不得复用 1，且拿到自己的回复
            const staleEvents = [];
            client.onReply((_cid, env) => staleEvents.push(env.id));
            const firstPromise = client.sendAsync(conn.clientId, {
                type: EnvelopeType.Request,
                id: 1,
                flag: 0x6001,
                payload: enc.encode("3"),
            });
            await new Promise((r) => setTimeout(r, 30));
            client.send(conn.clientId, {
                type: EnvelopeType.Cancel,
                id: 1,
                flag: 0,
                payload: new Uint8Array(0),
            });
            assert.equal(await firstPromise, null);
            const secondReply = await client.sendAsync(conn.clientId, {
                type: EnvelopeType.Request,
                flag: 0x6002,
                payload: enc.encode("7"),
            });
            assert.ok(secondReply !== null);
            assert.equal(secondReply.id, 3);
            assert.equal(dec.decode(secondReply.payload), "fresh:7");

            // 3. 快通道下 sendAuto(RESPONSE) 和 sendSync(RESPONSE) 立即返回且不死等
            let oversizedClientSend = null;
            client.onTask((cid, env) => {
                if (env.flag === 0x6101) {
                    void client.sendAuto(cid, {
                        type: EnvelopeType.Response,
                        id: env.id,
                        seq: env.seq,
                        flag: env.flag,
                        payload: enc.encode("auto-ok"),
                    });
                } else if (env.flag === 0x6102) {
                    const ret = client.sendSync(cid, {
                        type: EnvelopeType.Response,
                        id: env.id,
                        seq: env.seq,
                        flag: env.flag,
                        payload: enc.encode("sync-ok"),
                    });
                    assert.equal(ret, null);
                } else if (env.flag === 0x6103) {
                    const tooBig = new Uint8Array(64 * 1024 * 1024);
                    const r1 = client.send(cid, {
                        type: EnvelopeType.Response,
                        id: env.id,
                        seq: env.seq,
                        flag: env.flag,
                        payload: tooBig,
                    });
                    const r2 = client.send(cid, {
                        type: EnvelopeType.Response,
                        ctrl: EnvelopeCtrl.Error,
                        id: env.id,
                        seq: env.seq,
                        flag: env.flag,
                        payload: enc.encode("client-too-large"),
                    });
                    oversizedClientSend = [r1, r2 > 0];
                }
            });

            const autoRes = await client.sendAsync(conn.clientId, {
                type: EnvelopeType.Request,
                flag: 0x6003,
                payload: new Uint8Array(0),
            });
            assert.equal(dec.decode(autoRes.payload), "auto-ok");

            const syncRes = await client.sendAsync(conn.clientId, {
                type: EnvelopeType.Request,
                flag: 0x6004,
                payload: new Uint8Array(0),
            });
            assert.equal(dec.decode(syncRes.payload), "sync-ok");

            // 4. 客户端超 64 MiB 回复失败后保留资格，仍可改发 ERROR 回复
            const overRes = await client.sendAsync(conn.clientId, {
                type: EnvelopeType.Request,
                flag: 0x6005,
                payload: new Uint8Array(0),
            });
            assert.deepEqual(oversizedClientSend, [0, true]);
            const overParsed = JSON.parse(dec.decode(overRes.payload));
            assert.notEqual(overParsed.ctrl & EnvelopeCtrl.Error, 0);
            assert.equal(overParsed.text, "client-too-large");
        } finally {
            client.destroy();
            if (childHost.exitCode === null && childHost.signalCode === null) {
                childHost.kill("SIGKILL");
            }
        }
    },
);

test(
    "收口回归：2.1 显式在途 ID 互斥、2.2 同步重入禁异步/延迟及无处理器报错、2.4 seq=-1 校验与 CANCEL 单终态、2.5 onOpen 内关连接与 client.off",
    { timeout: 30000 },
    async (t) => {
        if (!fs.existsSync(hostUrl)) {
            skipMissing(t, "host/typescript/dist not built yet");
            return;
        }

        const childCode = `
            const { runtimeHost: runtime } = await import(${JSON.stringify(hostUrl)});
            const enc = new TextEncoder();
            const dec = new TextDecoder("utf-8");
            const deferred = [];

            runtime.on({
                onTask: (cid, env) => {
                    if (env.flag === 0x7101) {
                        // 2.1: 先收到的 id=5 暂存，收到第二条后才按顺序回复
                        deferred.push({ cid, id: env.id, seq: env.seq, payload: env.payload });
                        return;
                    }
                    if (env.flag === 0x7102) {
                        for (const item of deferred) {
                            runtime.reply({ clientId: item.cid, taskId: item.id, seq: item.seq, payload: item.payload });
                        }
                        deferred.length = 0;
                        runtime.reply({ clientId: cid, taskId: env.id, seq: env.seq, payload: env.payload });
                        return;
                    }
                    if (env.flag === 0x7201 || env.flag === 0x7202 || env.flag === 0x7203) {
                        // 2.2: 同步反向调用插件（延迟定时器 / async 抛错 / 无处理器）
                        const innerFlag = env.flag === 0x7201 ? 0x7301 : (env.flag === 0x7202 ? 0x7302 : 0x7303);
                        const rep = runtime.taskSync({ clientId: cid, flag: innerFlag, payload: new Uint8Array(0) });
                        runtime.reply({
                            clientId: cid,
                            taskId: env.id,
                            seq: env.seq,
                            payload: enc.encode(JSON.stringify({
                                ctrl: rep?.ctrl ?? 0,
                                text: rep ? dec.decode(rep.payload) : "null",
                            })),
                        });
                        return;
                    }
                    if (env.flag === 0x7401) {
                        // 2.4: 验证负数 seq 被拒，且 CANCEL 后再 reply 返回 false
                        const badCancel = runtime.cancel({ clientId: cid, taskId: env.id, seq: -1 });
                        const badReply = runtime.reply({ clientId: cid, taskId: env.id, seq: -1, payload: new Uint8Array([1]) });
                        const badReplyErr = runtime.replyError({ clientId: cid, taskId: env.id, seq: -1, payload: new Uint8Array([1]) });
                        const okCancel = runtime.cancel({ clientId: cid, taskId: env.id, seq: env.seq });
                        const replyAfterCancel = runtime.reply({ clientId: cid, taskId: env.id, seq: env.seq, payload: new Uint8Array([9]) });
                        runtime.task({
                            clientId: cid,
                            flag: 0x7402,
                            payload: enc.encode(JSON.stringify({ badCancel, badReply, badReplyErr, okCancel, replyAfterCancel })),
                        });
                        return;
                    }
                    runtime.reply({ clientId: cid, taskId: env.id, seq: env.seq, payload: env.payload });
                },
            });
            const ok = runtime.init({ hostType: "corner-cases-host" });
            process.stdout.write(JSON.stringify({ ok, port: runtime.hostInfo()?.hostPort ?? 0 }) + "\\n");
            setInterval(() => {}, 1000);
        `;

        const childHost = spawn(process.execPath, ["--input-type=module", "-e", childCode], {
            env: { ...process.env, RAPIDLINK_RUNTIME_DIR: TEST_RUNTIME_DIR },
            stdio: ["ignore", "pipe", "inherit"],
        });
        const client = new ChannelClient();
        const clientCloseInOpen = new ChannelClient();
        const enc = new TextEncoder();
        const dec = new TextDecoder("utf-8");

        try {
            const hostInfo = await readHostInfo(childHost);
            assert.equal(hostInfo.ok, true);

            // 2.5: onOpen 内立即 closeChannel 必须触发一次 onClose 且 connectChannelAsync 返回 { clientId: 0, app: null }
            await clientCloseInOpen.init();
            const closedInOpen = [];
            clientCloseInOpen.onOpen((cid) => {
                clientCloseInOpen.closeChannel(cid);
            });
            clientCloseInOpen.onClose((cid) => {
                closedInOpen.push(cid);
            });
            const abortedConn = await clientCloseInOpen.connectChannelAsync(hostInfo.port);
            assert.equal(abortedConn.clientId, 0);
            assert.equal(abortedConn.app, null);
            assert.equal(closedInOpen.length, 1);

            await client.init();
            const conn = await client.connectChannelAsync(hostInfo.port);
            assert.ok(conn.clientId > 0);
            assert.equal(client.isFastChannel(conn.clientId), true);

            // 2.1: 先 async id=5 再 sync id=5，sync 应前置失败且 async 收到自己的回复 10
            const p5 = client.sendAsync(conn.clientId, {
                type: EnvelopeType.Request,
                id: 5,
                flag: 0x7101,
                payload: new Uint8Array([10]),
            });
            const dupSync = client.sendSync(conn.clientId, {
                type: EnvelopeType.Request,
                id: 5,
                flag: 0x7102,
                payload: new Uint8Array([20]),
            });
            assert.equal(dupSync, null);
            const flushRep = await client.sendAsync(conn.clientId, {
                type: EnvelopeType.Request,
                flag: 0x7102,
                payload: new Uint8Array([99]),
            });
            assert.deepEqual(Array.from(flushRep.payload), [99]);
            const rep5 = await p5;
            assert.ok(rep5 !== null);
            assert.deepEqual(Array.from(rep5.payload), [10]);

            // 2.2: 同步重入期间（A）setTimeout 延迟回包、（B）async 抛错 均立即自动回 ERROR，不互锁
            const lid = client.onTask((cid, env) => {
                if (env.flag === 0x7301) {
                    setTimeout(() => {
                        client.send(cid, {
                            type: EnvelopeType.Response,
                            id: env.id,
                            seq: env.seq,
                            flag: env.flag,
                            payload: enc.encode("too-late"),
                        });
                    }, 5);
                    return;
                }
                if (env.flag === 0x7302) {
                    return Promise.reject(new Error("nested-async-boom"));
                }
            });
            assert.ok(lid > 0);

            const caseA = JSON.parse(dec.decode(client.sendRequestSync(conn.clientId, 0x7201, new Uint8Array(0))));
            assert.notEqual(caseA.ctrl & EnvelopeCtrl.Error, 0);
            assert.match(caseA.text, /Deferred reply is not supported/);

            const caseB = JSON.parse(dec.decode(client.sendRequestSync(conn.clientId, 0x7202, new Uint8Array(0))));
            assert.notEqual(caseB.ctrl & EnvelopeCtrl.Error, 0);
            assert.match(caseB.text, /Async handler is not supported/);

            // 5.6 + 2.2C: off() 移除监听器后，无处理器期望回执请求立即回传 ERROR ("No handler registered")
            assert.equal(client.off(lid), true);
            assert.equal(client.off(lid), false);
            const caseC = JSON.parse(dec.decode(client.sendRequestSync(conn.clientId, 0x7203, new Uint8Array(0))));
            assert.notEqual(caseC.ctrl & EnvelopeCtrl.Error, 0);
            assert.match(caseC.text, /No handler registered/);

            // 2.4: 宿主 seq=-1 被拒，且发送 CANCEL 后再 reply 返回 false
            const cancelReportPromise = new Promise((resolve) => {
                client.onTask((_cid, env) => {
                    if (env.flag === 0x7402) {
                        resolve(JSON.parse(dec.decode(env.payload)));
                    }
                });
            });
            const canceledByHost = await client.sendAsync(conn.clientId, {
                type: EnvelopeType.Request,
                flag: 0x7401,
                payload: new Uint8Array(0),
            });
            assert.equal(canceledByHost, null);
            const report = await cancelReportPromise;
            assert.deepEqual(report, {
                badCancel: false,
                badReply: false,
                badReplyErr: false,
                okCancel: true,
                replyAfterCancel: false,
            });
        } finally {
            client.destroy();
            clientCloseInOpen.destroy();
            if (childHost.exitCode === null && childHost.signalCode === null) {
                childHost.kill("SIGKILL");
            }
        }
    },
);

test("主入口只暴露常用 SDK，高级入口与主入口共享各自环境的实现", async () => {
    for (const [main, advanced] of [
        [await import("@rapidlink/client"), await import("@rapidlink/client/advanced")],
        [await import(browserUrl), await import(new URL("advanced.browser.js", browserUrl))],
    ]) {
        const client = new advanced.ChannelClient();
        assert.ok(client.connectManager() instanceof advanced.ConnectManager);
        assert.ok(client.taskManager() instanceof advanced.TaskManager);
        assert.ok(client.eventManager() instanceof advanced.EventManager);
        for (const name of ["ChannelClient", "RuntimeClientApplication", "registerLocalHost", "ConnectManager", "EEventState", "InitHostTask", "loadNativeConnectionBinding"]) {
            assert.equal(name in main, false);
            assert.ok(name in advanced);
        }
        assert.equal("buildInitScriptPacket" in advanced, false);
        assert.equal("WebsocketService" in advanced, false);
    }
});

test("事件派发保留监听快照，异常不影响其余回调", async t => {
    const { EngineEvent } = await import("@rapidlink/client/advanced");
    const event = new EngineEvent();
    const seen = [];
    const warnings = t.mock.method(console, "warn", () => {});
    event.on(1, () => { seen.push(1); event.removeListenerId(id); throw new Error("first"); });
    const id = event.on(1, () => { seen.push(2); throw new Error("second"); });
    event.on(1, async () => { seen.push(3); throw new Error("async"); });
    const result = event.emitCapturingError(1);
    assert.deepEqual(seen, [1, 2, 3]);
    assert.equal(result.error.message, "first");
    await assert.rejects(result.pendingPromises[0], /async/);
    event.emit(1);
    await Promise.resolve();
    assert.deepEqual(seen, [1, 2, 3, 1, 3]);
    assert.equal(warnings.mock.callCount(), 2);
});

test("按过滤字节共享一次 Open，句柄精确退订，函数移除全部登记", async t => {
    const { adapter, sent, receive } = await setupBusinessClient(t);
    const seen = [];
    const first = msg => seen.push(["first", msg.id]);
    const second = msg => seen.push(["second", msg.id]);
    const filter = Buffer.from([1, 0, 2]);
    const h1 = adapter.subscribe(72, filter, first);
    filter[0] = 9;
    const h2 = adapter.subscribe({ flag: 72, payload: Uint8Array.of(1, 0, 2) }, second);
    const h3 = adapter.subscribe(72, filter, first);
    const h4 = adapter.subscribe(73, filter, first);
    assert.equal(new Set([0, h1, h2, h3, h4]).size, 5);
    assert.deepEqual(sent.map(m => [m.ctrl, m.flag, ...m.payload]), [
        [EnvelopeCtrl.Open, 72, 1, 0, 2], [EnvelopeCtrl.Open, 72, 9, 0, 2], [EnvelopeCtrl.Open, 73, 9, 0, 2],
    ]);
    const [a, b, c] = sent.map(m => m.id);
    const push = id => receive({ type: EnvelopeType.Event, id, flag: 999, seq: 6 });
    push(a);
    push(b);
    assert.deepEqual(seen, [["first", a], ["second", a], ["first", b]]);
    assert.ok(adapter.unsubscribe(h1));
    assert.equal(adapter.unsubscribe(h1), false);
    assert.equal(sent.length, 3);
    push(a);
    assert.deepEqual(seen.at(-1), ["second", a]);
    assert.ok(adapter.unsubscribe(first));
    assert.equal(adapter.unsubscribe(first), false);
    assert.ok(adapter.unsubscribe(h2));
    assert.deepEqual(sent.slice(3).map(m => [m.ctrl, m.id]), [b, c, a].map(id => [EnvelopeCtrl.End, id]));
});

test("同一轮按注册快照派发，异步串行且只回最后一份字节", async t => {
    const { adapter, sent, receive } = await setupBusinessClient(t);
    const calls = [];
    const warn = t.mock.method(console, "warn", () => {});
    adapter.subscribe(73, msg => {
        calls.push(msg.id);
        adapter.unsubscribe(last);
        return Uint8Array.of(1);
    });
    adapter.subscribe(73, null, async () => {
        await Promise.resolve();
        calls.push(2);
        return Uint8Array.of(2);
    });
    adapter.subscribe(73, new Uint8Array(), () => { throw new Error("bad listener"); });
    adapter.subscribe(73, async () => { throw new Error("bad promise"); });
    const last = adapter.subscribe(73, () => { calls.push(3); return Uint8Array.of(3); });
    assert.equal(sent.length, 1);
    const id = sent[0].id;
    const frame = { type: EnvelopeType.Event, id, seq: 8, ctrl: EnvelopeCtrl.ExpectReply, causalityId: 123n };
    receive(frame);
    assert.deepEqual(calls, [id]);
    await new Promise(resolve => setImmediate(resolve));
    assert.deepEqual(calls, [id, 2, 3]);
    assert.equal(warn.mock.callCount(), 2);
    assert.equal(sent.length, 2);
    const reply = sent.at(-1);
    assert.deepEqual([reply.type, reply.id, reply.seq, reply.causalityId, ...reply.payload], [EnvelopeType.Response, id, 8, 123n, 3]);
    receive({ ...frame, seq: 10 });
    await new Promise(resolve => setImmediate(resolve));
    assert.deepEqual([...sent.at(-1).payload], [2]);
    receive({ ...frame, seq: 12, ctrl: EnvelopeCtrl.End });
    assert.equal(adapter.unsubscribe(last), false);
    assert.equal(sent.length, 3);
    assert.ok(adapter.subscribe(73, () => {}));
    assert.notEqual(sent.at(-1).id, id);
});

test("订阅发送失败可重试，原始订阅引用归零才发送 End", async t => {
    const { adapter, client, sent } = await setupBusinessClient(t);
    const send = client.connectManager().sendMsg;
    send.mock.mockImplementationOnce(() => false);
    const handler = () => {};
    assert.equal(adapter.subscribe(71, handler), 0);
    const handle = adapter.subscribe(71, handler);
    assert.ok(handle);
    send.mock.mockImplementationOnce(() => false);
    assert.equal(adapter.unsubscribe(handle), false);
    assert.ok(adapter.unsubscribe(handle));
    const eventId = adapter.subscribe({ flag: 71 });
    assert.equal(adapter.subscribe({ flag: 71, payload: new Uint8Array() }), eventId);
    assert.equal(adapter.subscribe({ eventId, flag: 72 }), 0);
    assert.ok(adapter.unsubscribe({ eventId }));
    assert.equal(adapter.subscribe({ eventId, flag: 72 }), eventId);
    assert.ok(adapter.unsubscribe(eventId));
    assert.deepEqual(sent.map(m => m.ctrl), [1, 2, 1, 1, 2]);
});

test("订阅手动回复或取消后，异步结果不再发包", async t => {
    const { adapter, receive, sent } = await setupBusinessClient(t);
    adapter.subscribe(12, async ({ id, seq }) => {
        if (seq === 2) adapter.reply({ taskId: id, seq, payload: Uint8Array.of(4) });
        return Uint8Array.of(3);
    });
    const id = sent[0].id;
    const frame = { type: EnvelopeType.Event, id, seq: 2, ctrl: EnvelopeCtrl.ExpectReply };
    receive(frame);
    receive({ ...frame, seq: 4 });
    receive({ type: EnvelopeType.Cancel, id, seq: 4 });
    await new Promise(resolve => setImmediate(resolve));
    assert.equal(sent.length, 2);
    assert.deepEqual([...sent[1].payload], [4]);
});

test("同步反调不等待订阅回调返回的 Promise", async t => {
    const { adapter, client, receive, sent } = await setupBusinessClient(t);
    adapter.subscribe(21, () => Promise.resolve(Uint8Array.of(9)));
    adapter.subscribe(21, () => Uint8Array.of(8));
    client.connectManager().sendSync.mock.mockImplementationOnce((_, data) => {
        const req = decodeEnvelope(data.slice());
        receive({ type: EnvelopeType.Event, ctrl: EnvelopeCtrl.ExpectReply | EnvelopeCtrl.Sync,
            id: sent[0].id, seq: 4, causalityId: req.causalityId });
        assert.deepEqual([...sent.at(-1).payload], [8]);
        return encodeEnvelope({ ...req, type: EnvelopeType.Response, ctrl: 0 });
    });
    assert.ok(adapter.taskSync({ flag: 42 }));
    await Promise.resolve();
    assert.equal(sent.length, 2);
});
