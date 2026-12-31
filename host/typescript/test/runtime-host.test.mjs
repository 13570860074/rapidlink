import assert from "node:assert/strict";
import crypto from "node:crypto";
import fs from "node:fs";
import http from "node:http";
import net from "node:net";
import os from "node:os";
import path from "node:path";
import test from "node:test";

// 使用独立测试目录验证本地文件锁宿主表，避免干扰系统真实环境
const TEST_RUNTIME_DIR = fs.mkdtempSync(path.join(os.tmpdir(), "rapidlink-ts-host-"));
process.env.RAPIDLINK_RUNTIME_DIR = TEST_RUNTIME_DIR;

const {
    RuntimeEnvelopeCtrl,
    RuntimeHost,
    RuntimeMessageType,
    RuntimeStreamType,
    runtimeHost: runtime,
} = await import("@rapidlink/host");
const {
    WASM_HOST_SAB_PROTOCOL,
    buildWasmHostWorkerScript,
} = await import("@rapidlink/host/wasm");

const FLAG_INIT_HOST = 0xffff0001;
const FLAG_INIT_CLIENT = 0xffff0002;
const FLAG_QUERY_HOST_INFO = 0xffff0003;

function encodeInitClient() {
    return Buffer.from(JSON.stringify({ protocol: "rapidlink", version: 1 }), "utf8");
}

function encodeEmptyJson() {
    return Buffer.from("{}", "utf8");
}

function decodeHostWireInfo(payload) {
    const doc = JSON.parse(Buffer.from(payload).toString("utf8"));
    assert.equal(typeof doc, "object");
    assert.ok(doc !== null && typeof doc.hostPort === "number");
    let metadata = new Uint8Array(0);
    if (typeof doc.metadata === "string" && doc.metadata.length > 0) {
        metadata = doc.metadataEncoding === "base64"
            ? new Uint8Array(Buffer.from(doc.metadata, "base64"))
            : new Uint8Array(Buffer.from(doc.metadata, "utf8"));
    }
    return {
        hostPort: doc.hostPort,
        processId: doc.processId ?? 0,
        envelopeProtoVersion: doc.envelopeProtoVersion ?? 1,
        hostType: doc.hostType ?? "",
        metadata,
    };
}

const HOST_PORT_START = 12500;

function localHttpGetJson(port, reqPath) {
    return new Promise((resolve, reject) => {
        const req = http.request(
            { host: "127.0.0.1", port, path: reqPath, method: "GET", timeout: 1000 },
            (res) => {
                const chunks = [];
                res.on("data", (c) => chunks.push(c));
                res.on("end", () => {
                    try {
                        const text = Buffer.concat(chunks).toString("utf8");
                        resolve({
                            status: res.statusCode,
                            headers: res.headers,
                            json: JSON.parse(text),
                        });
                    } catch (err) {
                        reject(err);
                    }
                });
            },
        );
        req.on("error", reject);
        req.on("timeout", () => {
            req.destroy(new Error("HTTP timeout"));
        });
        req.end();
    });
}

function packEnvelope({
    version = 1,
    type = RuntimeMessageType.Request,
    ctrl = RuntimeEnvelopeCtrl.None,
    id = 0,
    seq = 0,
    causalityId = 0n,
    flag = 0,
    payload = new Uint8Array(0),
}) {
    const body = Buffer.from(payload);
    const buf = Buffer.allocUnsafe(48 + body.length);
    buf.writeUInt32LE(version >>> 0, 0);
    buf.writeUInt16LE(type & 0xffff, 4);
    buf.writeUInt16LE(ctrl & 0xffff, 6);
    buf.writeBigUInt64LE(BigInt(id), 8);
    buf.writeBigUInt64LE(BigInt(seq), 16);
    buf.writeBigUInt64LE(causalityId, 24);
    buf.writeBigUInt64LE(0n, 32);
    buf.writeUInt32LE(flag >>> 0, 40);
    buf.writeUInt32LE(body.length >>> 0, 44);
    body.copy(buf, 48);
    return buf;
}

function unpackEnvelope(buf) {
    assert.ok(buf.length >= 48, `Envelope too short: ${buf.length}`);
    const payloadLen = buf.readUInt32LE(44);
    assert.equal(payloadLen, buf.length - 48);
    return {
        version: buf.readUInt32LE(0),
        type: buf.readUInt16LE(4),
        ctrl: buf.readUInt16LE(6),
        id: Number(buf.readBigUInt64LE(8)),
        seq: Number(buf.readBigUInt64LE(16)),
        causalityId: buf.readBigUInt64LE(24),
        flag: buf.readUInt32LE(40),
        payload: new Uint8Array(buf.subarray(48)),
    };
}

/** 轻量本地 WebSocket 客户端测试桩（零第三方依赖） */
class WsTestPeer {
    constructor(socket) {
        this.socket = socket;
        this.buffer = Buffer.alloc(0);
        this.frames = [];
        this.waiters = [];
        this.closed = false;

        socket.on("data", (chunk) => {
            this.buffer = Buffer.concat([this.buffer, chunk]);
            this._drainFrames();
        });
        socket.on("close", () => {
            this.closed = true;
            while (this.waiters.length > 0) {
                const waiter = this.waiters.shift();
                waiter.reject(new Error("WebSocket closed"));
            }
        });
    }

    static async connect(port) {
        const socket = net.createConnection({ host: "127.0.0.1", port });
        await new Promise((resolve, reject) => {
            socket.once("connect", resolve);
            socket.once("error", reject);
        });

        const key = crypto.randomBytes(16).toString("base64");
        const expectedAccept = crypto
            .createHash("sha1")
            .update(`${key}258EAFA5-E914-47DA-95CA-C5AB0DC85B11`)
            .digest("base64");

        const handshakeDone = new Promise((resolve, reject) => {
            let headBuf = Buffer.alloc(0);
            const onData = (chunk) => {
                headBuf = Buffer.concat([headBuf, chunk]);
                const marker = headBuf.indexOf("\r\n\r\n");
                if (marker === -1) {
                    return;
                }
                socket.off("data", onData);
                const headerStr = headBuf.subarray(0, marker + 4).toString("latin1");
                if (!headerStr.includes(" 101 ") || !headerStr.includes(expectedAccept)) {
                    reject(new Error(`Invalid WS upgrade response: ${headerStr}`));
                    return;
                }
                const remainder = headBuf.subarray(marker + 4);
                resolve(remainder);
            };
            socket.on("data", onData);
            socket.once("error", reject);
        });

        socket.write(
            `GET / HTTP/1.1\r\n` +
            `Host: 127.0.0.1:${port}\r\n` +
            `Upgrade: websocket\r\n` +
            `Connection: Upgrade\r\n` +
            `Sec-WebSocket-Key: ${key}\r\n` +
            `Sec-WebSocket-Version: 13\r\n\r\n`,
        );

        const remainder = await handshakeDone;
        const peer = new WsTestPeer(socket);
        if (remainder.length > 0) {
            peer.buffer = remainder;
            peer._drainFrames();
        }
        return peer;
    }

    _drainFrames() {
        while (this.buffer.length >= 2) {
            const first = this.buffer[0];
            const second = this.buffer[1];
            const opcode = first & 0x0f;
            const masked = (second & 0x80) !== 0;
            let len = second & 0x7f;
            let offset = 2;
            if (len === 126) {
                if (this.buffer.length < 4) {
                    return;
                }
                len = this.buffer.readUInt16BE(2);
                offset = 4;
            } else if (len === 127) {
                if (this.buffer.length < 10) {
                    return;
                }
                len = Number(this.buffer.readBigUInt64BE(2));
                offset = 10;
            }
            const maskBytes = masked ? 4 : 0;
            if (this.buffer.length < offset + maskBytes + len) {
                return;
            }
            let payload = Buffer.from(this.buffer.subarray(offset + maskBytes, offset + maskBytes + len));
            if (masked) {
                const mask = this.buffer.subarray(offset, offset + 4);
                for (let i = 0; i < payload.length; ++i) {
                    payload[i] ^= mask[i & 3];
                }
            }
            this.buffer = this.buffer.subarray(offset + maskBytes + len);
            if (opcode === 0x08) {
                this.close();
                return;
            }
            if (opcode === 0x02) {
                if (this.waiters.length > 0) {
                    this.waiters.shift().resolve(payload);
                } else {
                    this.frames.push(payload);
                }
            }
        }
    }

    sendBinary(data) {
        const payload = Buffer.from(data);
        const mask = crypto.randomBytes(4);
        let head;
        if (payload.length < 126) {
            head = Buffer.from([0x82, 0x80 | payload.length]);
        } else if (payload.length < 65536) {
            head = Buffer.allocUnsafe(4);
            head[0] = 0x82;
            head[1] = 0x80 | 126;
            head.writeUInt16BE(payload.length, 2);
        } else {
            head = Buffer.allocUnsafe(10);
            head[0] = 0x82;
            head[1] = 0x80 | 127;
            head.writeBigUInt64BE(BigInt(payload.length), 2);
        }
        const masked = Buffer.allocUnsafe(payload.length);
        for (let i = 0; i < payload.length; ++i) {
            masked[i] = payload[i] ^ mask[i & 3];
        }
        this.socket.write(Buffer.concat([head, mask, masked]));
    }

    nextFrame(timeoutMs = 3000) {
        if (this.frames.length > 0) {
            return Promise.resolve(this.frames.shift());
        }
        return new Promise((resolve, reject) => {
            const timer = setTimeout(() => {
                const idx = this.waiters.findIndex((w) => w.resolve === wrappedResolve);
                if (idx >= 0) {
                    this.waiters.splice(idx, 1);
                }
                reject(new Error("Timed out waiting for WS frame"));
            }, timeoutMs);
            const wrappedResolve = (frame) => {
                clearTimeout(timer);
                resolve(frame);
            };
            const wrappedReject = (err) => {
                clearTimeout(timer);
                reject(err);
            };
            this.waiters.push({ resolve: wrappedResolve, reject: wrappedReject });
        });
    }

    close() {
        if (!this.closed) {
            this.closed = true;
            this.socket.destroy();
        }
    }
}

test.after(() => {
    fs.rmSync(TEST_RUNTIME_DIR, { recursive: true, force: true });
});

test("Host 导出的消息类型和控制位与 Envelope V1 线格式一致", () => {
    assert.deepEqual([RuntimeMessageType.Event, RuntimeMessageType.Cancel], [4, 5]);
    assert.deepEqual([RuntimeEnvelopeCtrl.Error, RuntimeEnvelopeCtrl.ExpectReply], [0x0004, 0x0010]);
    assert.equal("Sync" in RuntimeEnvelopeCtrl, false);
});

test("WASM Worker 引导脚本导出完整、含宿主元数据同步钩子且零 Node 原生依赖", () => {
    assert.equal(WASM_HOST_SAB_PROTOCOL.MAGIC, 0x52504c57);
    assert.equal(WASM_HOST_SAB_PROTOCOL.HEADER_BYTES, 64);
    assert.equal(WASM_HOST_SAB_PROTOCOL.HDR_LAST_CLIENT_ID, 8);
    assert.equal(WASM_HOST_SAB_PROTOCOL.SLOT_REP_NOTIFY_SEQ, 6);
    assert.equal(WASM_HOST_SAB_PROTOCOL.SLOT_REP_WAITING, 7);
    const scriptSab = buildWasmHostWorkerScript({ isNodeEnv: false, isSab: true });
    const scriptFallback = buildWasmHostWorkerScript({
        isNodeEnv: true,
        isSab: false,
        initExport: "_custom_init",
        pollExport: "_custom_poll",
        shutdownExport: "_custom_shutdown",
        moduleFactoryName: "createModule$1",
    });
    assert.ok(scriptSab.includes("sabPump"));
    assert.ok(scriptSab.includes("__rapidlinkOnHostMeta"));
    assert.ok(scriptFallback.includes("_custom_init"));
    assert.ok(scriptFallback.includes("ns.createModule$1"));
    assert.ok(scriptFallback.includes("drainFallbackSlots"));
});

test("WASM Worker 在生成脚本前检查可选的导出名", () => {
    const options = { isNodeEnv: false, isSab: true };
    for (const key of ["initExport", "pollExport", "shutdownExport", "moduleFactoryName"]) {
        for (const value of ["", "0init", "bad-name", "nested.method", 42]) {
            assert.throws(() => buildWasmHostWorkerScript({ ...options, [key]: value }), {
                name: "TypeError", message: new RegExp(key),
            });
        }
    }
});

test("RuntimeHost 循环端口探测、本地锁文件宿主表、同端口 HTTP 发现、core 标准 JSON 控制握手与收发生命周期", async () => {
    assert.ok(runtime instanceof RuntimeHost);
    assert.equal(runtime.abiVersion(), 1);
    assert.equal(runtime.envelopeVersion(), 1);
    assert.equal(runtime.isInSyncWait(), false);
    assert.equal(runtime.hostInfo(), null);
    assert.equal(runtime.on({}), 0);
    assert.equal(runtime.onOpen(null), 0);

    const secondHost = new RuntimeHost();
    const openedMain = [];
    const openedSecond = [];
    const receivedTasks = [];
    const receivedEvents = [];

    const id1 = runtime.on({
        onOpen: (cid) => openedMain.push(cid),
        onTask: (cid, env) => {
            receivedTasks.push({ cid, env });
            if (env.flag === 1) {
                const ok = runtime.reply({
                    clientId: cid,
                    taskId: env.id,
                    seq: env.seq,
                    payload: new Uint8Array([9, 8, 7]),
                });
                assert.equal(ok, true);
            }
        },
        onEvent: (cid, env) => receivedEvents.push({ cid, env }),
    });
    const id2 = secondHost.onOpen((cid) => openedSecond.push(cid));
    assert.ok(id1 > 0 && id2 > 0 && id1 !== id2);

    const hostType = `ts-host-${process.pid}`;
    const binaryMeta = new Uint8Array([0x00, 0x42, 0xff, 0x10]);
    assert.equal(runtime.init({ hostType, metadata: binaryMeta }), true);

    const selfInfo = runtime.hostInfo();
    assert.ok(selfInfo !== null);
    const boundPort = selfInfo.hostPort;
    assert.ok(boundPort > 0);
    assert.equal(selfInfo.processId, process.pid);
    assert.equal(selfInfo.hostType, hostType);
    assert.deepEqual(Array.from(selfInfo.metadata), [0x00, 0x42, 0xff, 0x10]);
    const lockFilePath = path.join(TEST_RUNTIME_DIR, "hosts", `${process.pid}-${boundPort}.json`);
    assert.equal(fs.existsSync(lockFilePath), true);

    // 验证宿主互发现 listHosts() 与二进制 metadata
    const hosts1 = runtime.listHosts();
    assert.equal(hosts1.length, 1);
    assert.equal(hosts1[0].hostPort, boundPort);
    assert.equal(hosts1[0].hostType, hostType);
    assert.deepEqual(Array.from(hosts1[0].metadata), [0x00, 0x42, 0xff, 0x10]);

    // 验证原生端口范围及同端口 HTTP 发现接口（无伪 WebSocket 连接、带 PNA 跨域头）
    assert.ok(boundPort >= HOST_PORT_START && boundPort <= 65535);
    const httpResp = await localHttpGetJson(boundPort, "/.rapidlink/v1/hosts");
    assert.equal(httpResp.status, 200);
    assert.equal(httpResp.headers["access-control-allow-private-network"], "true");
    assert.equal(httpResp.json.magic, "RAPIDLINK_V1");
    assert.equal(httpResp.json.hosts.length, 1);
    assert.equal(httpResp.json.hosts[0].hostPort, boundPort);
    assert.equal(httpResp.json.hosts[0].metadataEncoding, "base64");
    assert.equal(openedMain.length, 0);

    let peer = null;
    try {
        peer = await WsTestPeer.connect(boundPort);
        const initEnv = unpackEnvelope(await peer.nextFrame(1000));
        assert.equal(initEnv.flag, FLAG_INIT_HOST);
        const wireInfo = decodeHostWireInfo(initEnv.payload);
        assert.equal(wireInfo.hostPort, boundPort);
        assert.equal(wireInfo.hostType, hostType);
        assert.deepEqual(Array.from(wireInfo.metadata), [0x00, 0x42, 0xff, 0x10]);

        peer.sendBinary(
            packEnvelope({
                type: RuntimeMessageType.Request,
                id: 0,
                flag: FLAG_INIT_CLIENT,
                payload: encodeInitClient(),
            }),
        );

        const deadline = Date.now() + 2000;
        while ((openedMain.length === 0 || openedSecond.length === 0) && Date.now() < deadline) {
            await new Promise((r) => setTimeout(r, 10));
        }
        assert.equal(openedMain.length, 1);
        assert.deepEqual(openedSecond, openedMain);
        const clientId = openedMain[0];

        // 解析失败也必须完成等待，随后同一连接仍能继续使用。
        peer.sendBinary(packEnvelope({
            type: RuntimeMessageType.Request,
            ctrl: RuntimeEnvelopeCtrl.ExpectReply,
            id: 99,
            flag: FLAG_QUERY_HOST_INFO,
            payload: new TextEncoder().encode("not json"),
        }));
        const failed = unpackEnvelope(await peer.nextFrame());
        assert.equal(failed.id, 99);
        assert.equal(failed.type, RuntimeMessageType.Response);
        assert.equal(failed.ctrl, RuntimeEnvelopeCtrl.Error);

        // 验证内部查询帧 FLAG_QUERY_HOST_INFO
        peer.sendBinary(
            packEnvelope({
                type: RuntimeMessageType.Request,
                ctrl: RuntimeEnvelopeCtrl.ExpectReply,
                id: 1,
                flag: FLAG_QUERY_HOST_INFO,
                payload: encodeEmptyJson(),
            }),
        );
        const queryReply = unpackEnvelope(await peer.nextFrame());
        assert.equal(queryReply.type, RuntimeMessageType.Response);
        assert.equal(queryReply.id, 1);
        assert.equal(decodeHostWireInfo(queryReply.payload).hostType, hostType);

        // 1. 客户端 -> 宿主普通请求（使用 flag=1 验证低段位 flag 完全归还用户业务）
        peer.sendBinary(
            packEnvelope({
                type: RuntimeMessageType.Request,
                ctrl: RuntimeEnvelopeCtrl.ExpectReply,
                id: 3,
                flag: 1,
                payload: new Uint8Array([1, 2, 3]),
            }),
        );
        const echoReply = unpackEnvelope(await peer.nextFrame());
        assert.equal(echoReply.type, RuntimeMessageType.Response);
        assert.equal(echoReply.id, 3);
        assert.deepEqual(Array.from(echoReply.payload), [9, 8, 7]);

        // 2. 宿主 -> 客户端 taskAsync（Promise 模式 + 回调模式双形态）
        const promiseReply = runtime.taskAsync({
            clientId,
            flag: 2001,
            payload: new Uint8Array([4, 5]),
        });
        const hostReq1 = unpackEnvelope(await peer.nextFrame());
        assert.equal(hostReq1.flag, 2001);
        assert.equal(hostReq1.id % 2, 0);
        peer.sendBinary(
            packEnvelope({
                type: RuntimeMessageType.Response,
                id: hostReq1.id,
                payload: new Uint8Array([6, 7]),
            }),
        );
        const resolved1 = await promiseReply;
        assert.ok(resolved1 !== null);
        const businessFields = ["ctrl", "flag", "id", "payload", "seq", "type"];
        assert.deepEqual(Object.keys(receivedTasks[0].env).sort(), businessFields);
        assert.deepEqual(Object.keys(resolved1).sort(), businessFields);
        assert.deepEqual(Array.from(resolved1.payload), [6, 7]);

        let cbReplyPayload = null;
        const cbSubmitted = runtime.taskAsync(
            { clientId, flag: 2002, payload: new Uint8Array([11]) },
            (cid, env) => {
                assert.equal(cid, clientId);
                cbReplyPayload = env ? Array.from(env.payload) : null;
            },
        );
        assert.equal(cbSubmitted, true);
        const hostReq2 = unpackEnvelope(await peer.nextFrame());
        peer.sendBinary(
            packEnvelope({
                type: RuntimeMessageType.Response,
                id: hostReq2.id,
                payload: new Uint8Array([22, 33]),
            }),
        );
        while (cbReplyPayload === null) {
            await new Promise((r) => setTimeout(r, 10));
        }
        assert.deepEqual(cbReplyPayload, [22, 33]);

        // 3. 宿主 -> 客户端 Stream 连续帧序号
        const streamId = runtime.stream({
            clientId,
            type: RuntimeStreamType.Open,
            flag: 3001,
            payload: new Uint8Array([1]),
        });
        assert.ok(streamId > 0);
        assert.equal(
            runtime.stream({
                clientId,
                taskId: streamId,
                type: RuntimeStreamType.Frame,
                payload: new Uint8Array([2]),
            }),
            streamId,
        );
        assert.equal(
            runtime.stream({
                clientId,
                taskId: streamId,
                type: RuntimeStreamType.End,
                payload: new Uint8Array([3]),
            }),
            streamId,
        );
        const s1 = unpackEnvelope(await peer.nextFrame());
        const s2 = unpackEnvelope(await peer.nextFrame());
        const s3 = unpackEnvelope(await peer.nextFrame());
        assert.deepEqual([s1.seq, s2.seq, s3.seq], [streamId + 2, streamId + 4, streamId + 6]);

        // 4. 事件订阅 OPEN -> eventCount / eventEnvelopes -> eventAsync 连续触发
        peer.sendBinary(
            packEnvelope({
                type: RuntimeMessageType.Event,
                ctrl: RuntimeEnvelopeCtrl.Open,
                id: 501,
                seq: 1,
                flag: 777,
                payload: new Uint8Array([0xaa]),
            }),
        );
        while (runtime.eventCount(777) !== 1) {
            await new Promise((r) => setTimeout(r, 10));
        }
        const snaps = runtime.eventEnvelopes(777);
        assert.equal(snaps.length, 1);
        assert.deepEqual(Object.keys(receivedEvents[0].env).sort(), businessFields);
        assert.deepEqual(Object.keys(snaps[0]).sort(), ["clientId", ...businessFields]);
        assert.equal(snaps[0].clientId, clientId);
        assert.equal(snaps[0].id, 501);
        assert.equal(snaps[0].flag, 777);
        assert.deepEqual(Array.from(snaps[0].payload), [0xaa]);

        assert.equal(runtime.event({ clientId, eventId: 501, payload: new Uint8Array([0xbb]) }), true);
        const ev1 = unpackEnvelope(await peer.nextFrame());
        assert.ok(ev1.seq > 0 && ev1.seq % 2 === 0);

        const ev2Promise = runtime.eventAsync({ clientId, eventId: 501, payload: new Uint8Array([0xcc]) });
        const ev2 = unpackEnvelope(await peer.nextFrame());
        assert.ok(ev2.seq > ev1.seq && ev2.seq % 2 === 0);
        peer.sendBinary(
            packEnvelope({
                type: RuntimeMessageType.Response,
                id: ev2.id,
                seq: ev2.seq,
                payload: new Uint8Array([0xdd]),
            }),
        );
        const ev2Ack = await ev2Promise;
        assert.ok(ev2Ack !== null);
        assert.deepEqual(Array.from(ev2Ack.payload), [0xdd]);

        // 5. destroy() 应主动移除锁文件、解析未决 taskAsync 为 null 并清空全部 JS 监听器
        const hangingPromise = runtime.taskAsync({ clientId, flag: 9999 });
        await peer.nextFrame();
        runtime.destroy();
        assert.equal(await hangingPromise, null);
        assert.equal(runtime.hostInfo(), null);
        assert.equal(fs.existsSync(lockFilePath), false);
        assert.equal(runtime.off(id1), false);
        assert.equal(secondHost.off(id2), false);
    } finally {
        if (peer) {
            peer.close();
        }
        runtime.destroy();
    }
});

test("事件按连接和订阅 ID 继承 flag，触发不修改订阅，业务快照隐藏 Sync", { timeout: 8000 }, async t => {
    const { Open, End, ExpectReply } = RuntimeEnvelopeCtrl;
    const wireSync = 0x0008;
    const id = 501;
    const peers = [];
    t.after(() => {
        for (const peer of peers) peer.close();
        runtime.destroy();
    });
    assert.equal(runtime.init({ hostType: "ts-event-flags" }), true);

    async function connect() {
        const peer = await WsTestPeer.connect(runtime.hostInfo().hostPort);
        peers.push(peer);
        assert.equal(unpackEnvelope(await peer.nextFrame()).flag, FLAG_INIT_HOST);
        const opened = Promise.withResolvers();
        const listener = runtime.onOpen(opened.resolve);
        peer.sendBinary(packEnvelope({ flag: FLAG_INIT_CLIENT, payload: encodeInitClient() }));
        const clientId = await opened.promise;
        runtime.off(listener);
        return { peer, clientId };
    }

    async function deliver({ peer, clientId }, seq, ctrl = 0, flag = 0) {
        const received = Promise.withResolvers();
        const listener = runtime.onEvent((cid, env) => received.resolve({ cid, env }));
        peer.sendBinary(packEnvelope({
            type: RuntimeMessageType.Event, ctrl, id, seq, flag, payload: Uint8Array.of(seq),
            causalityId: BigInt(seq),
        }));
        const { cid, env } = await received.promise;
        runtime.off(listener);
        assert.equal(cid, clientId);
        assert.equal(env.ctrl, ctrl & ~wireSync);
        assert.equal(env.seq, seq);
        assert.deepEqual(Array.from(env.payload), [seq]);
        if (ctrl & ExpectReply) {
            assert.equal(runtime.reply({ clientId, taskId: id, seq }), true);
            const response = unpackEnvelope(await peer.nextFrame());
            assert.equal(response.type, RuntimeMessageType.Response);
            assert.equal(response.causalityId, BigInt(seq));
        }
        return env.flag;
    }

    const a = await connect();
    const b = await connect();
    assert.equal(await deliver(a, 1, Open | ExpectReply | wireSync, 77), 77);
    assert.equal(await deliver(b, 3, Open, 88), 88);
    assert.equal(await deliver(a, 5, ExpectReply), 77);
    assert.equal(await deliver(b, 7, ExpectReply | wireSync), 88);
    assert.equal(await deliver(a, 9, 0, 99), 99);
    const [snapshot] = runtime.eventEnvelopes(77);
    assert.equal(snapshot.ctrl, Open | ExpectReply);
    assert.equal(snapshot.seq, 1);
    assert.deepEqual(Array.from(snapshot.payload), [1]);
    assert.equal(await deliver(a, 11, End), 77);
    assert.equal(await deliver(a, 13), 0);
    assert.equal(await deliver(b, 15), 88);
    assert.equal(await deliver(b, 17, Open, 66), 66);
    assert.equal(await deliver(b, 19), 66);
    assert.equal(await deliver(b, 21, End, 55), 55);
    assert.equal(runtime.eventCount(), 0);
});

test("多个异步任务立即发出，独立完成，Promise.all 在逆序回复时保持结果顺序", { timeout: 8000 }, async () => {
    const opened = new Promise((resolve) => runtime.onOpen(resolve));
    runtime.onTask(async (clientId, env) => {
        await new Promise((resolve) => setTimeout(resolve, 0));
        const replies = await Promise.all([4101, 4102].map((flag) => runtime.taskAsync({ clientId, flag })));
        runtime.reply({ clientId, taskId: env.id, payload: Uint8Array.from(replies.map((r) => r.payload[0])) });
    });
    let peer;
    try {
        assert.equal(runtime.init({ hostType: "ts-async-order" }), true);
        peer = await WsTestPeer.connect(runtime.hostInfo().hostPort);
        assert.equal(unpackEnvelope(await peer.nextFrame()).flag, FLAG_INIT_HOST);
        peer.sendBinary(packEnvelope({ flag: FLAG_INIT_CLIENT, payload: encodeInitClient() }));
        const clientId = await opened;
        const parent = runtime.taskAsync({ clientId, flag: 4100 });
        const sibling = runtime.taskAsync({ clientId, flag: 4103 });
        const outer = unpackEnvelope(await peer.nextFrame());
        const independent = unpackEnvelope(await peer.nextFrame());
        assert.deepEqual([outer.flag, independent.flag], [4100, 4103]);
        peer.sendBinary(packEnvelope({ id: 11, flag: 1, ctrl: RuntimeEnvelopeCtrl.ExpectReply }));

        const first = unpackEnvelope(await peer.nextFrame());
        const second = unpackEnvelope(await peer.nextFrame());
        assert.deepEqual([first.flag, second.flag], [4101, 4102]);
        peer.sendBinary(packEnvelope({ type: RuntimeMessageType.Response, id: second.id, payload: [2] }));
        peer.sendBinary(packEnvelope({ type: RuntimeMessageType.Response, id: independent.id }));
        assert.equal((await sibling).id, independent.id);
        peer.sendBinary(packEnvelope({ type: RuntimeMessageType.Response, id: first.id, payload: [1] }));
        const result = unpackEnvelope(await peer.nextFrame());
        assert.equal(result.id, 11);
        assert.deepEqual(Array.from(result.payload), [1, 2]);
        peer.sendBinary(packEnvelope({ type: RuntimeMessageType.Response, id: outer.id }));
        assert.equal((await parent).id, outer.id);
    } finally {
        peer?.close();
        runtime.destroy();
    }
});

test("宿主所有者独占初始化，其他包装实例销毁时只移除自身监听", () => {
    const owner = new RuntimeHost();
    const other = new RuntimeHost();
    try {
        assert.equal(owner.init({ hostType: "ts-owner" }), true);
        const port = owner.hostInfo().hostPort;
        const first = owner.onOpen(() => {});
        const second = other.onOpen(() => {});
        assert.equal(other.init(), false);
        other.destroy();
        assert.equal(owner.hostInfo().hostPort, port);
        assert.equal(other.off(second), false);
        assert.equal(owner.off(first), true);
        owner.destroy();
        assert.equal(other.init(), true);
        owner.destroy();
        assert.ok(other.hostInfo());
    } finally {
        owner.destroy();
        other.destroy();
    }
});
