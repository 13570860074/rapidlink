import assert from "node:assert/strict";
import test from "node:test";
import { decodeEnvelope, encodeEnvelope, EnvelopeCtrl, EnvelopeType } from "@rapidlink/envelope";
import { browserUrl } from "./support.mjs";
const {
    HOST_PORT_START, HOST_PORT_COUNT, MAX_CONTROL_METADATA_BYTES,
    RuntimeClient, WasmSabChannel, WasmSabHub,
    WASM_SAB_PROTOCOL: P, listLocalHosts, registerLocalHost,
} = await import(browserUrl);
const { InitClientTask, InitHostTask, Task, decodeJsonHostRecord, parseHostsDiscoveryJson } = await import(new URL("advanced.browser.js", browserUrl));

test("发现记录使用 hosts 数组，客户端握手要求当前协议标识和版本", () => {
    const host = { hostPort: 12500, hostType: "cad" };
    assert.equal(parseHostsDiscoveryJson(JSON.stringify({ hosts: [host] }))[0].hostPort, host.hostPort);
    assert.equal(parseHostsDiscoveryJson(JSON.stringify({ magic: "RAPIDLINK_V1", apps: [host] }), true), null);
    assert.equal(Task.validateHandshakePayload(Task.encodeHandshakePayload()), true);
    for (const value of [{}, { version: 1 }, { protocol: "rapidlink" }, { protocol: "rapidlink", version: 2 }]) {
        assert.equal(Task.validateHandshakePayload(Task.encodeJson(value)), false);
    }
});

test("宿主发现与双向握手使用统一的 metadata 字段，保留文本、空值和二进制内容", () => {
    const host = { hostPort: 12500, processId: 12, hostType: "cad" };
    const decoder = new TextDecoder();
    for (const [metadata, encoding] of [
        [new Uint8Array(), undefined],
        [new TextEncoder().encode("装配图"), "utf8"],
        [new Uint8Array(MAX_CONTROL_METADATA_BYTES).fill(255), "base64"],
    ]) {
        const bytes = InitHostTask.encode({ ...host, metadata });
        const record = JSON.parse(decoder.decode(bytes));
        assert.equal(record.metadataEncoding, encoding);
        assert.deepEqual(decodeJsonHostRecord(record).metadata, metadata);
        assert.deepEqual(InitHostTask.decode(bytes).metadata, metadata);

        const message = InitClientTask.buildEnvelope(1, { processId: 12, metadata });
        const hello = JSON.parse(decoder.decode(decodeEnvelope(message).payload));
        assert.deepEqual(Object.keys(hello).sort(), metadata.length
            ? ["metadata", "metadataEncoding", "processId", "protocol", "syncFlag", "version"]
            : ["processId", "protocol", "syncFlag", "version"]);
        assert.equal(hello.syncFlag, true);
        assert.equal(hello.processId, 12);
        assert.equal(hello.metadataEncoding, metadata.length ? "base64" : undefined);
        assert.equal(hello.metadata, metadata.length ? Buffer.from(metadata).toString("base64") : undefined);
    }
    assert.equal(InitHostTask.encode({ ...host, metadata: new Uint8Array(MAX_CONTROL_METADATA_BYTES + 1) }), null);
});

const { Request, Stream, Response, Cancel } = EnvelopeType;
function frame(type, id, seq, payload = new Uint8Array()) {
    const ctrl = type === Stream || type === Request ? EnvelopeCtrl.ExpectReply : EnvelopeCtrl.None;
    return encodeEnvelope({ type, id, seq, flag: 42, ctrl, payload });
}

function fixture(t) {
    const hub = WasmSabHub.create({ maxClients: 1, chunkCapacity: 4096 });
    const slot = hub.allocateSlot(1);
    const channel = new WasmSabChannel(hub, slot, 1);
    const frames = [];
    channel.onMsg(data => frames.push(data));
    t.after(() => {
        channel.close();
        hub.shutdown();
    });

    // 模拟 Worker 向回复槽提交分片，先写长度再发布就绪标志。
    const base = hub.slotCtrlBase(slot);
    function write(chunk) {
        assert.ok(chunk.length <= hub.chunkCapacity);
        assert.equal(Atomics.load(hub.i32, base + P.SLOT_REP_SEQ), 0);
        hub.u8.set(chunk, hub.slotRepByteOffset(slot));
        Atomics.store(hub.i32, base + P.SLOT_REP_SIZE, chunk.length);
        Atomics.store(hub.i32, base + P.SLOT_REP_SEQ, 1);
    }
    return { channel, frames, write };
}

test("跨槽包头、长负载、多帧合并和空负载都按原字节交付", t => {
    const { channel, frames, write } = fixture(t);
    const first = frame(Response, 1, 3, Uint8Array.from({ length: 10300 }, (_, i) => i % 251));
    const second = frame(Response, 2, 0);
    const third = frame(Response, 3, 0, Uint8Array.of(9));
    const all = Buffer.concat([first, second, third]);
    let offset = 0;
    for (const end of [1, 5, 31, 35, 4030, 8110, all.length]) {
        write(all.subarray(offset, end));
        channel.pump();
        offset = end;
    }
    write(second);
    channel.pump();
    assert.deepEqual(frames, [first, second, third, second]);
});

test("回调重入时保留下一帧的半个包头", t => {
    const { channel, frames, write } = fixture(t);
    const first = frame(Response, 1, 0);
    const next = frame(Response, 2, 0, new Uint8Array(80));
    channel.onMsg(data => {
        frames.push(data);
        if (frames.length === 1) {
            write(next.subarray(8));
            channel.pump();
        }
    });
    write(Buffer.concat([first, next.subarray(0, 8)]));
    channel.pump();
    assert.deepEqual(frames, [first, next]);
});

test("回调重入收包时，同一批的剩余帧先于下一槽派发", t => {
    const { channel, frames, write } = fixture(t);
    const first = frame(Request, 2, 0);
    const second = frame(Request, 4, 0);
    const third = frame(Request, 6, 0);
    channel.onMsg(data => {
        frames.push(data);
        if (frames.length === 1) {
            write(third);
            channel.pump();
        }
    });
    write(Buffer.concat([first, second]));
    channel.pump();
    assert.deepEqual(frames, [first, second, third]);
});

test("嵌套同步调用先处理同批的取消，后到的回复不能覆盖取消", t => {
    const { channel, frames, write } = fixture(t);
    const lateReply = frame(Response, 101, 7);
    let inner;
    channel.onMsg(data => {
        if (decodeEnvelope(data).type === Request) {
            write(lateReply);
            inner = channel.sendSync(frame(Stream, 101, 7));
        } else {
            frames.push(data);
        }
    });
    write(Buffer.concat([frame(Request, 2, 0), frame(Cancel, 101, 0)]));
    channel.pump();
    assert.equal(inner, null);
    assert.deepEqual(frames, [frame(Cancel, 101, 0), lateReply]);
});

test("整流取消结束同步等待并继续派发，指定序号只取消对应等待", t => {
    const { channel, frames, write } = fixture(t);
    const other = frame(Cancel, 101, 4);
    write(Buffer.concat([other, frame(Cancel, 101, 0)]));
    assert.equal(channel.sendSync(frame(Stream, 101, 7)), null);
    assert.deepEqual(frames, [other, frame(Cancel, 101, 0)]);
    write(frame(Cancel, 101, 9));
    assert.equal(channel.sendSync(frame(Stream, 101, 9)), null);
    assert.equal(frames.length, 2);
});

test("同步等待仍返回精确匹配的回复", t => {
    const { channel, frames, write } = fixture(t);
    const other = frame(Response, 103, 7);
    const reply = frame(Response, 101, 7, Uint8Array.of(8, 9));
    write(Buffer.concat([other, reply]));
    assert.deepEqual(channel.sendSync(frame(Stream, 101, 7)), reply);
    assert.deepEqual(frames, [other]);
});

test("同步等待中主动取消时本地立即结束，不依赖宿主再次回复", t => {
    const { channel, write } = fixture(t);
    t.mock.method(Atomics, "wait", (_view, _index, _expected, ms) => {
        if (ms !== 0) assert.fail("主动取消后不应再阻塞");
        return "not-equal";
    });
    channel.onMsg(() => {
        assert.equal(channel.send(frame(Cancel, 101, 7)), true);
    });
    write(frame(Request, 2, 0));
    assert.equal(channel.sendSync(frame(Stream, 101, 7)), null);
});

test("单向通知和回复不能进入同步等待", t => {
    const { channel } = fixture(t);
    t.mock.method(Atomics, "wait", (_view, _index, _expected, ms) => {
        if (ms !== 0) assert.fail("无需回执的帧不应进入等待");
        return "not-equal";
    });
    for (const type of [Request, Stream, EnvelopeType.Event, Response, Cancel]) {
        const data = encodeEnvelope({ type, id: 101, flag: 42, payload: new Uint8Array() });
        assert.equal(channel.sendSync(data), null);
    }
});

test("普通请求只接收同序号的回复，seq 为零的回复不能匹配其他序号", t => {
    const { channel, frames, write } = fixture(t);
    const other = frame(Response, 101, 0);
    const reply = frame(Response, 101, 7);
    write(Buffer.concat([other, reply]));
    assert.deepEqual(channel.sendSync(frame(Request, 101, 7)), reply);
    assert.deepEqual(frames, [other]);
});

test("同 ID 嵌套时，指定序号的取消只结束内层，整任务取消同时结束外层", t => {
    for (const seq of [7, 0]) {
        const { channel, frames, write } = fixture(t);
        const outerReply = frame(Response, 101, 3);
        let inner;
        channel.onMsg(data => {
            if (decodeEnvelope(data).type !== Request) {
                frames.push(data);
                return;
            }
            write(Buffer.concat([frame(Cancel, 101, seq), outerReply]));
            inner = channel.sendSync(frame(Request, 101, 7));
        });
        write(frame(Request, 200, 0));
        const outer = channel.sendSync(frame(Request, 101, 3));
        assert.equal(inner, null);
        assert.deepEqual(outer, seq === 0 ? null : outerReply);
        assert.deepEqual(frames, seq === 0 ? [frame(Cancel, 101, 0), outerReply] : []);
    }
});

test("分片发送和等待回复各超过 30 秒仍能完成同步调用", t => {
    const { channel, write } = fixture(t);
    const reply = frame(Response, 101, 7, Uint8Array.of(8, 9));
    let now = 0;
    const waits = [];
    t.mock.method(Date, "now", () => now);
    t.mock.method(Atomics, "wait", (view, index, expected, ms) => {
        if (ms === 0) return "not-equal"; // Atomics.wait 能力探测
        waits.push(ms);
        assert.ok(waits.length <= 4);
        now += 31000;
        // 模拟宿主在第二次唤醒时取走首个分片，第四次唤醒时返回回复。
        if (waits.length === 2) Atomics.store(view, index, 0);
        if (waits.length === 4) write(reply);
        return "timed-out";
    });
    const request = frame(Stream, 101, 7, new Uint8Array(4096));
    assert.deepEqual(channel.sendSync(request), reply);
    assert.deepEqual(waits, [5, 5, 50, 50]);
});

function submitReply(hub, slot, data) {
    const base = hub.slotCtrlBase(slot);
    assert.equal(Atomics.load(hub.i32, base + P.SLOT_REP_SEQ), 0);
    hub.u8.set(data, hub.slotRepByteOffset(slot));
    Atomics.store(hub.i32, base + P.SLOT_REP_SIZE, data.length);
    Atomics.store(hub.i32, base + P.SLOT_REP_SEQ, 1);
    Atomics.add(hub.i32, P.HDR_REPLY_WAKE_SEQ, 1);
    Atomics.notify(hub.i32, P.HDR_REPLY_WAKE_SEQ);
}

function hostHello(hostPort, clientId, syncFlag = false) {
    return encodeEnvelope({
        type: EnvelopeType.Request, ctrl: EnvelopeCtrl.None, flag: InitHostTask.kFlag,
        id: 0, seq: 0, payload: InitHostTask.encode({ hostPort, clientId, hostType: "cad", processId: 1, syncFlag }),
    });
}

test("WASM 主动首发，忽略更高版本首包，收到同版本补发后不再重复握手", async t => {
    const client = new RuntimeClient();
    const sent = [];
    const opened = [];
    let receive;
    const reg = registerLocalHost({
        hostType: "cad",
        createChannel() {
            return {
                isOpen: () => true,
                onMsg(fn) { receive = fn; },
                onClose() {}, close() {},
                send(bytes) { sent.push(decodeEnvelope(bytes)); return true; },
            };
        },
    });
    t.after(() => { client.destroy(); reg.dispose(); });
    await client.init();
    client.onOpen(id => opened.push(id));
    const bind = client.connectChannelAsync(reg.hostPort);
    assert.equal(sent.length, 1);
    const offer = sent[0];
    assert.equal(offer.flag, InitClientTask.kFlag);
    const higher = hostHello(reg.hostPort, 1);
    new DataView(higher.buffer, higher.byteOffset).setUint32(0, offer.version + 1, true);
    receive(higher);
    assert.deepEqual(opened, []);
    receive(hostHello(reg.hostPort, 1));
    const { clientId, app } = await bind;
    assert.ok(clientId > 0);
    assert.equal(app.envelopeProtoVersion, offer.version);
    assert.deepEqual(opened, [clientId]);
    assert.equal(sent.length, 1);
});

test("SAB 整流取消同时结束同步调用和两个异步调用，不影响其他流", async t => {
    const hub = WasmSabHub.create({ maxClients: 1, chunkCapacity: 4096 });
    const reg = registerLocalHost({ hub, hostType: "cad" });
    const client = new RuntimeClient();
    t.after(() => {
        client.destroy();
        reg.dispose();
        hub.shutdown();
    });
    await client.init();
    const bind = client.connectChannelAsync(reg.hostPort);
    const base = hub.slotCtrlBase(0);
    const id = Atomics.load(hub.i32, base + P.SLOT_CLIENT_ID);
    Atomics.store(hub.i32, base + P.SLOT_STATE, P.SLOT_STATE_OPEN);
    submitReply(hub, 0, hostHello(reg.hostPort, id));
    const { clientId } = await bind;
    assert.equal(clientId, id);

    const replies = [];
    const cancelEvents = [];
    client.onCancel((_cid, env) => cancelEvents.push(env.id));
    const stream = { type: Stream, flag: 42, id: 101, ctrl: EnvelopeCtrl.Open };
    const send = request => client.sendAsync(id, request).then(reply => replies.push(reply?.id ?? null));
    const first = send({ ...stream, seq: 103 });
    const second = send({ ...stream, seq: 105, ctrl: 0 });
    const other = send({ ...stream, id: 201, seq: 203 });
    submitReply(hub, 0, frame(Cancel, 101, 0));
    assert.equal(client.sendSync(id, { ...stream, seq: 107, ctrl: 0 }), null);
    await Promise.all([first, second]);
    assert.deepEqual(replies, [null, null]);
    assert.deepEqual(cancelEvents, []);
    submitReply(hub, 0, Buffer.concat([frame(Cancel, 301, 0), frame(Response, 201, 203)]));
    await Promise.all([first, second, other]);
    assert.deepEqual(replies, [null, null, 201]);
    assert.deepEqual(cancelEvents, [301]);
});

test("同一宿主的两个 Runtime 绑定不同槽位，SAB 加速和自动同步策略独立", async t => {
    const hub = WasmSabHub.create({ maxClients: 2, chunkCapacity: 4096 });
    const reg = registerLocalHost({ hub, hostType: "cad" });
    const clients = [new RuntimeClient(), new RuntimeClient()];
    t.after(() => {
        for (const client of clients) client.destroy();
        reg.dispose();
        hub.shutdown();
    });
    await Promise.all(clients.map(client => client.init()));
    const binds = clients.map(client => client.connectChannelAsync(reg.hostPort));
    const ids = clients.map((_, slot) => {
        const base = hub.slotCtrlBase(slot);
        const id = Atomics.load(hub.i32, base + P.SLOT_CLIENT_ID);
        assert.ok(id > 0);
        Atomics.store(hub.i32, base + P.SLOT_STATE, P.SLOT_STATE_OPEN);
        submitReply(hub, slot, hostHello(reg.hostPort, id));
        return id;
    });
    assert.notEqual(ids[0], ids[1]);
    const connections = await Promise.all(binds);
    for (const [i, client] of clients.entries()) {
        assert.equal(connections[i].clientId, ids[i]);
        assert.equal(client.isFastChannel(ids[i]), true);
        assert.equal(client.supportsSync(ids[i]), true);
        assert.equal(client.connectManager().shouldUseSync(ids[i]), false);
    }
});

test("不同 Worker 挂载同一 Hub 时通过共享头协调连接编号", () => {
    const hub = WasmSabHub.create({ maxClients: 1, chunkCapacity: 4096 });
    const peer = WasmSabHub.fromBuffer(hub.buffer);
    assert.equal(hub.reserveClientId(100), 101);
    assert.equal(peer.reserveClientId(100), 102);
    assert.equal(hub.reserveClientId(110), 111);
    hub.shutdown();
});

test("槽位复用后，旧通道不能读写或关闭新连接", t => {
    const hub = WasmSabHub.create({ maxClients: 1, chunkCapacity: 4096 });
    const slot = hub.allocateSlot(101);
    const old = new WasmSabChannel(hub, slot, 101);
    t.after(() => { old.close(); hub.shutdown(); });
    const base = hub.slotCtrlBase(slot);
    Atomics.store(hub.i32, base + P.SLOT_CLIENT_ID, 0);
    Atomics.store(hub.i32, base + P.SLOT_STATE, P.SLOT_STATE_FREE);
    assert.equal(hub.allocateSlot(102), slot);
    Atomics.store(hub.i32, base + P.SLOT_STATE, P.SLOT_STATE_OPEN);
    assert.equal(old.isOpen(), false);
    assert.equal(old.send(frame(Stream, 1, 1)), false);
    old.pump();
    assert.equal(Atomics.load(hub.i32, base + P.SLOT_REQ_SEQ), 0);
    assert.equal(Atomics.load(hub.i32, base + P.SLOT_STATE), P.SLOT_STATE_OPEN);
    assert.equal(Atomics.load(hub.i32, base + P.SLOT_CLIENT_ID), 102);
});

test("浏览器跳过空宿主表，保留探测范围外的宿主，首端口命中时只发一次请求", async t => {
    const client = new RuntimeClient();
    await client.init();
    t.after(() => client.destroy());
    const requested = [];
    const highPort = HOST_PORT_START + HOST_PORT_COUNT;
    let activePort;
    t.mock.method(globalThis, "fetch", async url => {
        const hostPort = Number(new URL(url).port);
        requested.push(hostPort);
        const hosts = hostPort === activePort
            ? [{ hostPort, hostType: "cad" }, { hostPort: highPort, hostType: "cae" }]
            : [];
        return globalThis.Response.json({ magic: "RAPIDLINK_V1", hosts });
    });
    for (const port of [HOST_PORT_START, HOST_PORT_START + 2, null]) {
        requested.length = 0;
        activePort = port;
        const hosts = await client.runHostAppsAsync({ scanRemotePorts: true });
        assert.deepEqual(hosts.map(h => h.hostPort), port === null ? [] : [port, highPort]);
        assert.equal(requested[0], HOST_PORT_START);
        assert.ok(!requested.includes(highPort));
        assert.equal(requested.length, port === HOST_PORT_START ? 1 : HOST_PORT_COUNT);
    }
});

test("固定 WASM 端口与 TCP 隔离，非法端口不会改写 Hub 或注册表", t => {
    const hub = WasmSabHub.create({ maxClients: 1, chunkCapacity: 4096 });
    t.after(() => hub.shutdown());
    const previous = listLocalHosts();
    for (const hostPort of [-1, 0, 12500, 65535, 65536.5, 0x80000000, NaN, Infinity, null]) {
        assert.throws(() => registerLocalHost({ hostPort, hub, hostType: "invalid" }), RangeError);
        assert.throws(() => WasmSabHub.create({ virtualPort: hostPort }), RangeError);
        assert.throws(() => hub.setVirtualPort(hostPort), RangeError);
    }
    assert.equal(hub.virtualPort(), 0);
    assert.deepEqual(listLocalHosts(), previous);
    for (const hostPort of [65536, 0x7fffffff]) {
        const reg = registerLocalHost({ hostPort, hub, hostType: "cad" });
        try {
            assert.equal(reg.hostPort, hostPort);
            assert.equal(hub.virtualPort(), hostPort);
        } finally {
            reg.dispose();
        }
    }
});

test("同端口重新注册后旧句柄不能覆盖或注销新宿主", t => {
    const old = registerLocalHost({ hostType: "old", createChannel: () => null });
    const current = registerLocalHost({ hostPort: old.hostPort, hostType: "new", createChannel: () => null });
    t.after(() => current.dispose());
    assert.equal(old.setMetadata("stale"), false);
    assert.equal(old.updateMeta({ hostType: "stale" }), false);
    old.dispose();
    assert.equal(listLocalHosts().find(host => host.hostPort === current.hostPort)?.hostType, "new");
});

test("仅支持异步的自定义通道即使启用 allowSyncAuto 也能收发业务请求", async t => {
    const reg = registerLocalHost({
        hostType: "cad", allowSyncAuto: true,
        createChannel(clientId, port) {
            let receive;
            queueMicrotask(() => receive?.(hostHello(port, clientId)));
            return {
                isOpen: () => true,
                onMsg: handler => { receive = handler; },
                onClose() {}, close() {},
                send(data) {
                    const req = decodeEnvelope(data);
                    if (req.flag === 42) {
                        queueMicrotask(() => receive?.(frame(Response, req.id, req.seq, Uint8Array.of(9))));
                    }
                    return true;
                },
            };
        },
    });
    const runtime = new RuntimeClient();
    t.after(() => { runtime.destroy(); reg.dispose(); });
    await runtime.init();
    const { clientId } = await runtime.connectChannelAsync(reg.hostPort);
    assert.ok(clientId > 0);
    assert.equal(runtime.isFastChannel(clientId), false);
    assert.equal(runtime.supportsSync(clientId), false);
    const reply = await runtime.sendAuto(clientId, { type: EnvelopeType.Request, flag: 42 });
    assert.deepEqual(reply?.payload, Uint8Array.of(9));
});

test("按实际调用入口和握手结果选择 Sync，不改动调用者信封或暴露协商字段", async t => {
    const client = new RuntimeClient();
    t.after(() => client.destroy());
    await client.init();
    const { ExpectReply, Sync, Open } = EnvelopeCtrl;
    for (const [enabled, auto] of [[false, true], [true, true], [true, false]]) {
        const sent = [];
        const reg = registerLocalHost({
            hostType: "cad", allowSyncAuto: auto,
            createChannel(cid, port) {
                let receive;
                queueMicrotask(() => receive(hostHello(port, cid, enabled)));
                return {
                    isOpen: () => true, onMsg(fn) { receive = fn; }, onClose() {}, close() {},
                    send(data) {
                        const msg = decodeEnvelope(data);
                        if (msg.flag === InitClientTask.kFlag) return true;
                        sent.push(["send", msg.ctrl]);
                        if (msg.ctrl & ExpectReply) receive(frame(Response, msg.id, msg.seq));
                        return true;
                    },
                    sendSync(data) {
                        const msg = decodeEnvelope(data);
                        sent.push(["sync", msg.ctrl]);
                        return frame(Response, msg.id, msg.seq, Uint8Array.of(9));
                    },
                };
            },
        });
        t.after(() => reg.dispose());
        const { clientId: id, app } = await client.connectChannelAsync(reg.hostPort);
        assert.ok(id);
        assert.equal("syncFlag" in app, false);
        const request = Object.freeze({ type: Request, flag: 42 });
        assert.ok(client.sendSync(id, request));
        assert.deepEqual(client.sendRequestSync(id, 42, new Uint8Array()), Uint8Array.of(9));
        assert.ok(await client.sendAuto(id, request));
        assert.ok(client.sendSync(id, { type: Stream, ctrl: Open }));
        assert.ok(client.sendSync(id, { type: EnvelopeType.Event, ctrl: Open }));
        assert.ok(await client.sendAsync(id, { ...request, ctrl: Sync }));
        assert.ok(client.send(id, request, () => {}));
        assert.ok(client.send(id, { ...request, ctrl: ExpectReply | Sync }));
        assert.ok(client.send(id, { ...request, ctrl: Sync }));
        const ctrl = enabled ? ExpectReply | Sync : ExpectReply;
        assert.deepEqual(sent, [
            ["sync", ctrl], ["sync", ctrl], auto ? ["sync", ctrl] : ["send", ExpectReply],
            ["sync", Open | ctrl], ["sync", Open | ctrl],
            ["send", ExpectReply], ["send", ExpectReply], ["send", ExpectReply], ["send", 0],
        ]);
        client.closeChannel(id);
    }
});

test("CID 只沿直接反调传递，独立同步请求在业务前被拒绝，延迟回复仍回传原 CID", async t => {
    const client = new RuntimeClient();
    const { ExpectReply, Sync, Error: ErrorCtrl } = EnvelopeCtrl;
    let receive;
    const requests = [], responses = [], handled = [];
    const reg = registerLocalHost({
        hostType: "cad",
        createChannel(cid, port) {
            queueMicrotask(() => receive(hostHello(port, cid, true)));
            return {
                isOpen: () => true, onMsg(fn) { receive = fn; }, onClose() {}, close() {},
                send(bytes) {
                    const msg = decodeEnvelope(bytes);
                    if (msg.type === Response) responses.push(msg);
                    if (msg.type === Request && msg.flag === 13) {
                        requests.push(msg);
                        receive(encodeEnvelope({ ...msg, type: Response, ctrl: 0 }));
                    }
                    return true;
                },
                sendSync(bytes) {
                    const msg = decodeEnvelope(bytes);
                    requests.push(msg);
                    if (msg.flag === 10) {
                        const callback = { type: Request, id: 2, flag: 11, ctrl: Sync | ExpectReply, payload: new Uint8Array() };
                        for (const causalityId of [0n, msg.causalityId ^ (1n << 63n), msg.causalityId]) {
                            receive(encodeEnvelope({ ...callback, causalityId }));
                        }
                    }
                    return encodeEnvelope({ ...msg, type: Response, ctrl: 0 });
                },
            };
        },
    });
    t.after(() => { client.destroy(); reg.dispose(); });
    await client.init();
    const { clientId } = await client.connectChannelAsync(reg.hostPort);
    client.onTask((cid, env) => {
        handled.push(env.id);
        assert.ok(!("causalityId" in env) && !("reserved" in env));
        if (env.id === 2) {
            client.sendRequestSync(cid, 12, new Uint8Array());
            client.sendAsync(cid, { type: Request, flag: 13 });
            client.send(cid, { type: Response, id: env.id });
        } else {
            return Promise.resolve().then(() => client.send(cid, { type: Response, id: env.id }));
        }
    });
    const result = client.sendSync(clientId, { type: Request, flag: 10, causalityId: 0n });
    assert.ok(!("causalityId" in result) && !("reserved" in result));
    const chain = requests[0].causalityId;
    assert.notEqual(chain, 0n);
    assert.deepEqual(handled, [2]);
    assert.deepEqual(responses.map(r => [r.ctrl, r.causalityId, new TextDecoder().decode(r.payload)]), [
        [ErrorCtrl, 0n, "Busy"], [ErrorCtrl, chain ^ (1n << 63n), "Busy"], [0, chain, ""],
    ]);
    await new Promise(resolve => setImmediate(resolve));
    client.sendRequestSync(clientId, 14, new Uint8Array());
    assert.deepEqual(requests.map(r => r.flag), [10, 12, 13, 14]);
    assert.equal(requests[1].causalityId, chain);
    assert.equal(new Set(requests.map(r => r.causalityId)).size, 3);
    assert.ok(requests.every(r => r.causalityId !== 0n && r.reserved === 0n));
    const delayed = 0xfedcba9876543210n;
    receive(encodeEnvelope({ type: Request, id: 4, ctrl: ExpectReply, flag: 15, causalityId: delayed, payload: new Uint8Array() }));
    await new Promise(resolve => setImmediate(resolve));
    assert.equal(responses[3].causalityId, delayed);
});

test("同步等待暂存独立请求和流帧，保留载荷，处理取消、同流步进和断连", async t => {
    const client = new RuntimeClient();
    const { ExpectReply, Sync, Open, End } = EnvelopeCtrl;
    const trace = [], responses = [];
    let receive;
    const reg = registerLocalHost({
        hostType: "cad",
        createChannel(cid, port) {
            queueMicrotask(() => receive(hostHello(port, cid, true)));
            return {
                isOpen: () => true, onMsg(fn) { receive = fn; }, onClose() {}, close() {},
                send(data) {
                    const msg = decodeEnvelope(data);
                    if (msg.type === Response) responses.push([msg.id, msg.seq, msg.ctrl]);
                    return true;
                },
                sendSync(data) {
                    const msg = decodeEnvelope(data);
                    const push = (type, id, seq, ctrl) => {
                        const causalityId = ctrl & Sync ? msg.causalityId : BigInt(id);
                        const raw = encodeEnvelope({ type, id, seq, ctrl, causalityId, flag: 42, payload: Uint8Array.of(id) });
                        receive(raw);
                        raw.fill(0);
                    };
                    push(Request, 2, 0, ExpectReply);
                    if (msg.flag === 1) {
                        push(Request, 4, 0, ExpectReply);
                        push(Cancel, 4, 0, 0);
                        push(Stream, 6, 2, Open | ExpectReply);
                        push(Stream, 6, 4, End);
                        push(Stream, 8, 2, Open | ExpectReply);
                        push(Stream, 8, 4, ExpectReply | Sync);
                        push(EnvelopeType.Event, 10, 2, Open | ExpectReply);
                        push(Cancel, 10, 2, 0);
                        push(Request, 12, 0, ExpectReply | Sync);
                        push(Request, 14, 0, 0);
                    }
                    return frame(Response, msg.id, msg.seq);
                },
            };
        },
    });
    t.after(() => { client.destroy(); reg.dispose(); });
    await client.init();
    const { clientId } = await client.connectChannelAsync(reg.hostPort);
    const handle = async (cid, env) => {
        trace.push([env.payload[0], env.seq, env.ctrl, client.isWaitingSync()]);
        // 延期请求可以正常等待微任务，不会触发同步重入的自动错误回包。
        if (env.id === 2) await Promise.resolve();
        if (env.ctrl & ExpectReply) client.send(cid, { type: Response, id: env.id, seq: env.seq });
    };
    client.onTask(handle);
    client.onStream(handle);
    client.onEvent(handle);
    assert.ok(client.sendSync(clientId, { type: Request, flag: 1 }));
    assert.deepEqual(trace, [
        [8, 2, Open | ExpectReply, true], [8, 4, ExpectReply, true],
        [12, 0, ExpectReply, true], [14, 0, 0, true],
    ]);
    await new Promise(resolve => setImmediate(resolve));
    assert.deepEqual(trace.slice(4), [
        [2, 0, ExpectReply, false], [6, 2, Open | ExpectReply, false], [6, 4, End, false],
    ]);
    assert.deepEqual(responses, [[8, 2, 0], [8, 4, 0], [12, 0, 0], [6, 2, 0], [2, 0, 0]]);
    assert.ok(client.sendSync(clientId, { type: Request, flag: 2 }));
    client.closeChannel(clientId);
    await new Promise(resolve => setImmediate(resolve));
    assert.equal(trace.length, 7);
});

test("同步泵先匹配异步回复，退出业务栈后按序派发快照，回调不可递归", async t => {
    let receive;
    const client = new RuntimeClient();
    const reg = registerLocalHost({
        hostType: "cad",
        createChannel(cid, port) {
            queueMicrotask(() => receive(hostHello(port, cid)));
            return {
                isOpen: () => true, onMsg(fn) { receive = fn; }, onClose() {}, close() {},
                send() { return true; },
                sendSync(data) {
                    const { flag, id } = decodeEnvelope(data);
                    const reply = frame(Response, flag, 0, Uint8Array.of(flag));
                    receive(reply);
                    reply.fill(0);
                    return frame(Response, id, 0);
                },
            };
        },
    });
    t.after(() => { client.destroy(); reg.dispose(); });
    await client.init();
    const { clientId } = await client.connectChannelAsync(reg.hostPort);
    const trace = [];
    const sync = flag => client.sendSync(clientId, { type: Request, flag });
    const record = reply => trace.push([reply?.payload[0], client.isWaitingSync()]);
    client.onReply((_cid, reply) => record(reply));
    client.send(clientId, { type: Request, id: 1 }, reply => {
        record(reply);
        sync(5);
        trace.push("return");
    });
    client.send(clientId, { type: Request, id: 3, ctrl: EnvelopeCtrl.ExpectReply });
    client.send(clientId, { type: Request, id: 5 }, record);
    assert.ok(sync(1));
    assert.ok(sync(3));
    assert.deepEqual(trace, []);
    await new Promise(resolve => setImmediate(resolve));
    assert.deepEqual(trace, [[1, false], "return", [3, false], [5, false]]);
});

test("延期发送支持取消后复用同一 ID，未发送的请求拒绝提前回复，通道失败只结算一次", async t => {
    const client = new RuntimeClient();
    const sent = [], trace = [];
    let receive;
    const reg = registerLocalHost({
        hostType: "cad",
        createChannel(cid, port) {
            queueMicrotask(() => receive(hostHello(port, cid)));
            return {
                isOpen: () => true, onMsg(fn) { receive = fn; }, onClose() {}, close() {},
                send(data) {
                    const msg = decodeEnvelope(data);
                    if (msg.type !== Request || msg.flag !== 42) return true;
                    sent.push([msg.id, msg.payload[0]]);
                    if (msg.id !== 3) return false;
                    receive(frame(Response, msg.id, 0, msg.payload));
                    return true;
                },
                sendSync(data) {
                    const { id } = decodeEnvelope(data);
                    receive(frame(Request, 2, 0));
                    return frame(Response, id, 0);
                },
            };
        },
    });
    t.after(() => { client.destroy(); reg.dispose(); });
    await client.init();
    const { clientId } = await client.connectChannelAsync(reg.hostPort);
    client.onCancel((_cid, msg) => trace.push(["cancel", msg.id]));
    client.onTask((cid, env) => {
        const req = { type: Request, id: 3, flag: 42, payload: Uint8Array.of(1) };
        client.send(cid, req, reply => trace.push(["old", reply]));
        client.send(cid, { type: Cancel, id: 3 });
        req.payload[0] = 2;
        client.send(cid, req, reply => trace.push(["new", reply?.payload[0]]));
        receive(frame(Response, 3, 0, Uint8Array.of(99)));
        client.send(cid, { ...req, id: 5 }, reply => trace.push(["failed", reply]));
        client.send(cid, { ...req, id: 7, ctrl: EnvelopeCtrl.ExpectReply });
        client.send(cid, { type: Response, id: env.id, seq: env.seq });
    });
    assert.ok(client.sendSync(clientId, { type: Request, id: 1 }));
    assert.deepEqual(trace, []);
    assert.deepEqual(sent, []);
    await new Promise(resolve => setImmediate(resolve));
    assert.deepEqual(sent, [[3, 2], [5, 2], [7, 2]]);
    assert.deepEqual(trace, [["old", null], ["new", 2], ["failed", null], ["cancel", 7]]);
});

test("只有有效的同流后续帧才能带出延期帧，通道重入不会覆盖后续帧", async t => {
    const client = new RuntimeClient();
    const sent = [];
    let receive, opened;
    const reg = registerLocalHost({
        hostType: "cad",
        createChannel(cid, port) {
            queueMicrotask(() => receive(hostHello(port, cid)));
            return {
                isOpen: () => true, onMsg(fn) { receive = fn; }, onClose() {}, close() {},
                send(data) {
                    const msg = decodeEnvelope(data);
                    if (msg.type === Stream) {
                        sent.push(msg.seq);
                        receive(frame(Response, msg.id, msg.seq));
                        client.send(cid, { type: Request, flag: 9 });
                    }
                    return true;
                },
                sendSync(data) {
                    const msg = decodeEnvelope(data);
                    sent.push(msg.seq);
                    return frame(Response, msg.id, msg.seq);
                },
            };
        },
    });
    t.after(() => { client.destroy(); reg.dispose(); });
    await client.init();
    const { clientId } = await client.connectChannelAsync(reg.hostPort);
    const open = { type: Stream, ctrl: EnvelopeCtrl.Open, id: 3, seq: 5 };
    client.onTask((cid, env) => {
        opened = client.sendAsync(cid, open);
        client.send(cid, { type: Response, id: env.id, seq: env.seq });
    });
    receive(frame(Request, 2, 0));
    assert.equal(client.send(clientId, { type: Stream, id: 3, seq: 4 }), 0);
    assert.equal(client.sendSync(clientId, open), null);
    assert.deepEqual(sent, []);
    assert.equal(client.sendSync(clientId, { type: Stream, id: 3, seq: 7 })?.seq, 7);
    assert.deepEqual(sent, [5, 7]);
    assert.equal((await opened)?.seq, 5);
});

test("无 callback 的 ExpectReply 与同步、异步等待互斥，取消和失败后可以复用", async t => {
    const client = new RuntimeClient();
    const sent = [], fallback = [];
    let receive, failNext = false, nestedResult;
    const request = { type: Request, id: 3, flag: 42, ctrl: EnvelopeCtrl.ExpectReply };
    const reg = registerLocalHost({
        hostType: "cad",
        createChannel(cid, port) {
            queueMicrotask(() => receive?.(hostHello(port, cid)));
            return {
                isOpen: () => true,
                onMsg(fn) { receive = fn; },
                onClose() {}, close() {},
                send(data) {
                    const msg = decodeEnvelope(data);
                    if (msg.flag === 42) {
                        sent.push(msg.id);
                    }
                    if (failNext) {
                        failNext = false;
                        return false;
                    }
                    return true;
                },
                sendSync(data) {
                    const { id, seq } = decodeEnvelope(data);
                    nestedResult = client.send(cid, request);
                    return frame(Response, id, seq);
                },
            };
        },
    });
    t.after(() => { client.destroy(); reg.dispose(); });
    await client.init();
    const events = [];
    client.onOpen(id => events.push(id));
    const early = await client.connectChannelAsync(reg.hostPort, id => {
        client.closeChannel(id);
        return true;
    });
    assert.equal(early.clientId, 0);
    assert.deepEqual(events, []);
    const { clientId: cid } = await client.connectChannelAsync(reg.hostPort);
    client.onReply((_cid, msg) => fallback.push(msg.id));

    const pending = client.sendAsync(cid, request);
    assert.equal(client.send(cid, request), 0);
    assert.deepEqual(sent, [3]);
    receive(frame(Response, 3, 0, Uint8Array.of(8)));
    assert.deepEqual((await pending)?.payload, Uint8Array.of(8));

    assert.equal(client.send(cid, request), 3);
    assert.equal(await client.sendAsync(cid, request), null);
    assert.equal(client.sendSync(cid, request), null);
    assert.equal(nestedResult, undefined);
    receive(frame(Response, 3, 0));
    assert.deepEqual(fallback, [3]);
    assert.equal(client.sendSync(cid, request)?.id, 3);
    assert.equal(nestedResult, 0);

    const warnings = t.mock.method(console, "warn", () => {});
    assert.equal(client.send(cid, request, async () => { throw new Error("reply callback"); }), 3);
    receive(frame(Response, 3, 0));
    await Promise.resolve();
    assert.equal(warnings.mock.callCount(), 1);
    assert.match(warnings.mock.calls[0].arguments[1].message, /reply callback/);

    failNext = true;
    assert.equal(client.send(cid, request), 0);
    assert.equal(client.send(cid, request), 3);
    receive(frame(Cancel, 3, 0));
    assert.equal(client.send(cid, request), 3);
    assert.equal(client.send(cid, { type: Cancel, id: 3 }), 3);
    assert.equal(client.send(cid, request), 3);
    client.closeChannel(cid);
    assert.equal(client.sendSync(cid, request), null);
    assert.equal(client.taskManager().m_clients.size, 0);
});

test("SAB 遇到无法定位下一帧的包头时关闭会话，同步等待返回 null", t => {
    for (const version of [0, 2]) {
        const { channel, frames, write } = fixture(t);
        let closes = 0;
        channel.onClose(() => ++closes);
        const packet = frame(Response, 101, 0);
        new DataView(packet.buffer, packet.byteOffset).setUint32(0, version, true);
        if (version === 2) {
            write(packet.subarray(0, 2));
            channel.pump();
            assert.equal(channel.isOpen(), true);
        }
        write(version === 2 ? packet.subarray(2) : packet);
        assert.equal(channel.sendSync(frame(Request, 101, 0)), null);
        channel.close();
        assert.equal(closes, 1);
        assert.deepEqual(frames, []);
    }
});
