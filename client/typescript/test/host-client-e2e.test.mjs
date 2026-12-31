import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { once } from "node:events";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { advancedBrowserUrl, hostUrl, readHostInfo, skipMissing, startWorkerClient } from "./support.mjs";
import { MessageChannel, Worker, receiveMessageOnPort } from "node:worker_threads";
import { decodeEnvelope, encodeEnvelope, EnvelopeCtrl, EnvelopeType } from "@rapidlink/envelope";

// 隔离测试宿主表目录
const TEST_RUNTIME_DIR = fs.mkdtempSync(path.join(os.tmpdir(), "rapidlink-装配图 e2e-"));
process.env.RAPIDLINK_RUNTIME_DIR = TEST_RUNTIME_DIR;

const {
    HOST_PORT_END,
    HOST_PORT_START,
    ChannelClient,
    WasmSabHub,
    registerLocalHost,
    loadNativeConnectionBinding,
} = await import("@rapidlink/client/advanced");

/** 在真实连接上混用同步和异步，先取消单帧，再取消整条流。 */
async function checkStreamCancellation(client, clientId) {
    const stream = { type: EnvelopeType.Stream, id: 10001, flag: 0x7200, payload: Uint8Array.of(7) };
    const unhandled = [];
    const listener = client.onCancel((_cid, env) => unhandled.push(env));
    try {
        const results = [];
        const pending = client.sendAsync(clientId, { ...stream, seq: 10003, ctrl: EnvelopeCtrl.Open })
            .then(result => results.push(result));
        // 在发起同步 XHR 前确认宿主已处理前面的 WebSocket 帧。
        assert.ok(await client.sendAsync(clientId, { type: EnvelopeType.Request, flag: 0x1001, payload: Uint8Array.of(1) }));
        assert.equal(client.sendSync(clientId, { ...stream, seq: 10005 }), null);
        await Promise.resolve();
        assert.deepEqual(results, []);
        assert.equal(client.sendSync(clientId, { ...stream, seq: 10007 }), null);
        await pending;
        assert.deepEqual(results, [null], "整流取消应在关闭连接前完成异步请求");
        assert.equal(client.sendSync(clientId, { ...stream, id: 10009, seq: 10011, ctrl: EnvelopeCtrl.Open }), null);
        assert.deepEqual(unhandled, [], "同步等待已匹配的取消不能重复通知 onCancel");
    } finally {
        client.off(listener);
    }
}

function cancelStream(runtime, clientId, env) {
    if (env.seq === 10003 || env.seq === 10013) return;
    runtime.cancel({ clientId, taskId: env.id, seq: env.seq === 10005 ? env.seq : 0 });
}

function localHttpGet(port, reqPath) {
    return new Promise((resolve, reject) => {
        const req = http.request(
            { host: "127.0.0.1", port, path: reqPath, method: "GET", timeout: 1000 },
            (res) => {
                const chunks = [];
                res.on("data", (c) => chunks.push(c));
                res.on("end", () => {
                    resolve({
                        status: res.statusCode,
                        headers: res.headers,
                        body: Buffer.concat(chunks).toString("utf8"),
                    });
                });
            },
        );
        req.on("error", reject);
        req.end();
    });
}

test.after(() => {
    fs.rmSync(TEST_RUNTIME_DIR, { recursive: true, force: true });
});

test("WASM 本地虚拟宿主注册、metadata 动态同步与注销清理", async () => {
    const hub = WasmSabHub.create({ maxClients: 2, chunkCapacity: 4096 });
    const reg = registerLocalHost({
        hostType: "wasm-cad-kernel",
        metadata: JSON.stringify({ doc: "gearbox.step" }),
        hub,
    });

    const client = new ChannelClient();
    try {
        await client.init();
        const found1 = await client.runHostAppsAsync({ scanRemotePorts: false });
        assert.equal(found1.length, 1);
        assert.equal(found1[0].hostPort, reg.hostPort);
        assert.equal(found1[0].hostType, "wasm-cad-kernel");
        assert.equal(Buffer.from(found1[0].metadata).toString("utf8"), '{"doc":"gearbox.step"}');

        // 模拟 Worker 回传 host-meta 更新二进制元数据
        const binMeta = new Uint8Array([0x00, 0xaa, 0xbb, 0xff]);
        assert.equal(reg.setMetadata(binMeta), true);
        const found2 = await client.runHostAppsAsync({ scanRemotePorts: false });
        assert.deepEqual(Array.from(found2[0].metadata), [0x00, 0xaa, 0xbb, 0xff]);

        reg.dispose();
        const emptyList = await client.runHostAppsAsync({ scanRemotePorts: false });
        assert.equal(emptyList.length, 0);
    } finally {
        client.destroy();
        reg.dispose();
        hub.shutdown();
    }
});

test("端口占用顺延、每条 WebSocket 同端口 HTTP、Host <-> Host 互发现、浏览器发现与跨进程共享内存同步/异步 RPC", async (t) => {
    if (!fs.existsSync(hostUrl)) {
        skipMissing(t, "host/typescript/dist not built yet");
        return;
    }
    const { runtimeHost: hostRuntime } = await import(hostUrl);

    // 1. 故意先用第三方伪 HTTP 服务占住起始端口 12500，验证宿主循环判断端口已开启后自动顺延绑定后续端口，且浏览器仍可无感发现
    const occupier = http.createServer((_req, res) => {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end(JSON.stringify({ service: "third-party-unrelated-app" }));
    });
    try {
        occupier.listen(HOST_PORT_START, "127.0.0.1");
        await once(occupier, "listening");
        t.after(() => new Promise(resolve => occupier.close(resolve)));
    } catch (err) {
        // 真实第三方进程占用首端口时同样应验证顺延，避免向该进程发送 HTTP 请求。
        if (err.code !== "EADDRINUSE") throw err;
        const fetch = globalThis.fetch;
        t.mock.method(globalThis, "fetch", (url, options) =>
            Number(new URL(url).port) === HOST_PORT_START
                ? Promise.resolve(new Response(null, { status: 404 }))
                : fetch(url, options));
    }

    // 2. 启动一个独立子进程 Host，验证跳过 12500 绑定后续端口、真实双宿主并发在线、跨进程共享内存 sendRequestSync 以及 SIGKILL 死文件自动清理
    const childCode = `
        const { runtimeHost: runtime } = await import(${JSON.stringify(hostUrl)});
        let openCount = 0;
        runtime.on({
            onStream: (cid, env) => (${cancelStream})(runtime, cid, env),
            onOpen: () => { openCount++; },
            onTask: (cid, env) => {
                if (env.flag === 0x7500) {
                    runtime.task({ clientId: cid, flag: 0x7501, payload: env.payload });
                    runtime.task({ clientId: cid, flag: 0x7502, payload: env.payload });
                    return;
                }
                if (env.flag === 0x7520) {
                    const direct = runtime.taskSync({ clientId: cid, flag: 0x7521 });
                    return Promise.resolve().then(() => {
                        const later = runtime.taskSync({ clientId: cid, flag: 0x7522 });
                        runtime.reply({ clientId: cid, taskId: env.id,
                            payload: Uint8Array.of(direct.ctrl, later.ctrl, ...later.payload) });
                    });
                }
                if (env.flag === 0x7510) {
                    runtime.taskSync({ clientId: cid, flag: 0x7511, payload: env.payload });
                    return;
                }
                const out = new Uint8Array(env.payload.length + 1);
                out.set(env.payload, 0);
                out[env.payload.length] = env.flag & 0xff;
                runtime.reply({ clientId: cid, taskId: env.id, seq: env.seq, payload: out });
            },
        });
        const ok = runtime.init({
            hostType: "peer-cad-worker",
            metadata: Uint8Array.of(0, 0xaa, 0xbb, 0xff),
        });
        process.stdout.write(JSON.stringify({ ok, port: runtime.hostInfo()?.hostPort ?? 0, pid: process.pid }) + "\\n");
        setInterval(() => {}, 1000);
    `;
    const childHost = spawn(process.execPath, ["--input-type=module", "-e", childCode], {
        env: { ...process.env, RAPIDLINK_RUNTIME_DIR: TEST_RUNTIME_DIR },
        stdio: ["ignore", "pipe", "inherit"],
    });
    const childInfo = await readHostInfo(childHost);
    assert.equal(childInfo.ok, true);
    assert.ok(childInfo.port > HOST_PORT_START && childInfo.port <= HOST_PORT_END);

    // 3. 在当前进程内再启动第二个 Host，验证循环跳过已开启端口（12500 与 childInfo.port）且每条 WebSocket 均有独立同端口 HTTP
    const localHostOpenEvents = [];
    hostRuntime.on({
        onOpen: (cid) => localHostOpenEvents.push(cid),
        onTask: (cid, env) => {
            const out = new Uint8Array(env.payload.length + 1);
            out.set(env.payload, 0);
            out[env.payload.length] = env.flag & 0xff;
            hostRuntime.reply({ clientId: cid, taskId: env.id, seq: env.seq, payload: out });
        },
    });
    const localHostType = `native-cad-${process.pid}`;
    const localMeta = JSON.stringify({ activeFile: "turbine.prt", ready: true });
    assert.equal(
        hostRuntime.init({
            hostType: localHostType,
            metadata: localMeta,
        }),
        true,
    );
    const localHostInfo = hostRuntime.hostInfo();
    assert.ok(localHostInfo !== null);
    const localBoundPort = localHostInfo.hostPort;
    assert.ok(
        localBoundPort > HOST_PORT_START &&
        localBoundPort <= 65535 &&
        localBoundPort !== childInfo.port,
    );

    const nativeClient = new ChannelClient();
    await nativeClient.init();

    try {
        // 验证两条 WebSocket 端口各自均承载对应的同端口 HTTP（/.rapidlink/v1/info 精确返回各自宿主实例信息）
        const childHttpInfo = await localHttpGet(childInfo.port, "/.rapidlink/v1/info");
        assert.equal(childHttpInfo.status, 200);
        assert.equal(JSON.parse(childHttpInfo.body).host.hostPort, childInfo.port);
        assert.equal(JSON.parse(childHttpInfo.body).host.hostType, "peer-cad-worker");

        const localHttpInfo = await localHttpGet(localBoundPort, "/.rapidlink/v1/info");
        assert.equal(localHttpInfo.status, 200);
        assert.equal(JSON.parse(localHttpInfo.body).host.hostPort, localBoundPort);
        assert.equal(JSON.parse(localHttpInfo.body).host.hostType, localHostType);

        // 验证宿主互发现（本进程 Host 直接看到自己与子进程 Host 共 2 台实例）
        const peerHosts = hostRuntime.listHosts();
        assert.equal(peerHosts.length, 2);
        assert.deepEqual(
            peerHosts.map((h) => h.hostPort).sort((a, b) => a - b),
            [localBoundPort, childInfo.port].sort((a, b) => a - b),
        );

        // 两端独立读取同一批注册文件，字段、顺序和元数据编码应一致。
        const binding = loadNativeConnectionBinding();
        const httpHosts = await localHttpGet(localBoundPort, "/.rapidlink/v1/hosts");
        assert.equal(httpHosts.status, 200);
        assert.deepEqual(JSON.parse(binding.runHostAppsString()), JSON.parse(httpHosts.body));

        const discoveredList = await nativeClient.runHostAppsAsync();
        assert.equal(discoveredList.length, 2);
        const childEntry = discoveredList.find((h) => h.hostPort === childInfo.port);
        assert.ok(childEntry);
        assert.deepEqual(Array.from(childEntry.metadata), [0, 0xaa, 0xbb, 0xff]);
        const localEntry = discoveredList.find((h) => h.hostPort === localBoundPort);
        assert.ok(localEntry);
        assert.equal(Buffer.from(localEntry.metadata).toString("utf8"), localMeta);
        assert.equal(localHostOpenEvents.length, 0, "Discovery must not trigger fake onOpen on Host");

        // 4. 模拟纯浏览器端（12500 被第三方占住时通过后续宿主同端口 HTTP 发现 + 纯 WebSocket 标准 JSON 握手 + 业务帧收发）
        if (typeof globalThis.WebSocket === "undefined") {
            const wsMod = await import("ws");
            globalThis.WebSocket = wsMod.WebSocket ?? wsMod.default;
        }
        const browserModule = await import(advancedBrowserUrl);
        const browserClient = new browserModule.ChannelClient();
        await browserClient.init();
        try {
            const browserDiscovered = await browserClient.runHostAppsAsync();
            assert.equal(browserDiscovered.length, 2);
            assert.equal(localHostOpenEvents.length, 0, "HTTP discovery must never trigger WebSocket onOpen");

            const wsConn = await browserClient.connectChannelAsync(localBoundPort);
            assert.ok(wsConn.clientId > 0);
            assert.equal(wsConn.app?.hostType, localHostType);
            assert.equal(Buffer.from(wsConn.app?.metadata ?? []).toString("utf8"), localMeta);

            const wsReply = await browserClient.sendAsync(wsConn.clientId, {
                type: EnvelopeType.Request,
                ctrl: EnvelopeCtrl.ExpectReply,
                flag: 1,
                payload: new Uint8Array([10, 20, 30]),
            });
            assert.ok(wsReply !== null);
            assert.deepEqual(Array.from(wsReply.payload), [10, 20, 30, 1]);
            browserClient.closeChannel(wsConn.clientId);
        } finally {
            browserClient.destroy();
        }

        // 5. Native Client 连接独立子进程 Host：自动升级 Fast Track 共享内存 + 异步 sendAsync + 同步零拷贝 sendRequestSync
        const nativeConn = await nativeClient.connectChannelAsync(childInfo.port);
        assert.ok(nativeConn.clientId > 0);
        assert.equal(nativeConn.app?.hostPort, childInfo.port);
        assert.equal(nativeClient.isFastChannel(nativeConn.clientId), true);

        assert.equal(await startWorkerClient(), "ERR_RAPIDLINK_NATIVE_IN_USE");
        await checkStreamCancellation(nativeClient, nativeConn.clientId);
        const asyncRep = await nativeClient.sendAsync(nativeConn.clientId, {
            type: EnvelopeType.Request,
            ctrl: EnvelopeCtrl.ExpectReply,
            flag: 5,
            payload: new Uint8Array([7, 8, 9]),
        });
        assert.ok(asyncRep !== null);
        assert.deepEqual(Array.from(asyncRep.payload), [7, 8, 9, 5]);

        const syncRepPayload = nativeClient.sendRequestSync(nativeConn.clientId, 9, new Uint8Array([42, 99]));
        assert.ok(syncRepPayload !== null);
        assert.deepEqual(Array.from(syncRepPayload), [42, 99, 9]);

        // 预注册、缓冲区溢出和常规路径都必须按请求本身的非零 seq 匹配。
        const request = encodeEnvelope({
            type: EnvelopeType.Request, ctrl: EnvelopeCtrl.ExpectReply, id: 901, seq: 7,
            flag: 9, payload: Uint8Array.of(42),
        });
        const fixed = new Uint8Array(128);
        const slot = binding.registerSyncBuffers(request, fixed);
        assert.ok(slot > 0);
        try {
            // 预注册槽的版本与实际包头冲突时，不能向宿主发送这条请求。
            assert.equal(binding.sendSyncFast(nativeConn.clientId, request.length, 901, 2, slot), 0);
            const size = binding.sendSyncFast(nativeConn.clientId, request.length, 901, 1, slot);
            assert.ok(size > 0);
            assert.equal(decodeEnvelope(fixed.subarray(0, size)).seq, 7);
        } finally {
            binding.registerSyncBuffers(null, null, slot);
        }
        const count = binding.sendSyncInto(nativeConn.clientId, request, request.length, new Uint8Array(1));
        assert.ok(count < 0);
        const overflow = binding.takeSyncOverflow();
        assert.equal(overflow.length, -count);
        assert.equal(decodeEnvelope(overflow).seq, 7);
        assert.deepEqual(binding.sendSync(nativeConn.clientId, request), overflow);

        // 宿主连发两个通知。第一个回调重入同步查询时，第二个通知必须先于查询结果派发。
        const trace = [];
        const done = Promise.withResolvers();
        const listener = nativeClient.onTask((cid, env) => {
            trace.push(env.flag);
            if (env.flag === 0x7501) {
                const reply = nativeClient.sendRequestSync(cid, 9, Uint8Array.of(1));
                trace.push(reply?.[1]);
                done.resolve();
            }
        });
        assert.ok(nativeClient.send(nativeConn.clientId, { type: EnvelopeType.Request, flag: 0x7500 }) > 0);
        await done.promise;
        nativeClient.off(listener);
        assert.deepEqual(trace, [0x7501, 0x7502, 9]);

        // Node 在同步回调中可以直接反调。处理器返回后的微任务须新开调用链。
        const nested = [];
        const onNested = nativeClient.onTask((cid, env) => {
            nested.push(env.flag);
            nativeClient.send(cid, { type: EnvelopeType.Response, id: env.id });
        });
        const result = nativeClient.sendRequestSync(nativeConn.clientId, 0x7520, new Uint8Array());
        nativeClient.off(onNested);
        assert.deepEqual(nested, [0x7521]);
        assert.deepEqual(result, Uint8Array.of(0, EnvelopeCtrl.Error, ...new TextEncoder().encode("Busy")));

        // 同步等待中销毁最后一个 Runtime，退出等待时不得再访问已释放的连接或缓冲区。
        let destroyed = false;
        nativeClient.onTask((_cid, env) => {
            if (env.flag === 0x7511) {
                nativeClient.destroy();
                destroyed = true;
            }
        });
        assert.equal(nativeClient.sendRequestSync(nativeConn.clientId, 0x7510, new Uint8Array()), null);
        assert.equal(destroyed, true);
        await nativeClient.init();
        const reconnected = await nativeClient.connectChannelAsync(childInfo.port);
        assert.ok(reconnected.clientId > 0);
        assert.equal(nativeClient.isFastChannel(reconnected.clientId), true, "导入 Browser 后 Node 仍使用原生通道");
        assert.deepEqual(nativeClient.sendRequestSync(reconnected.clientId, 9, Uint8Array.of(3)), Uint8Array.of(3, 9));
        nativeClient.closeChannel(reconnected.clientId);

        // 6. 模拟子进程 Host 异常崩溃（SIGKILL），验证 OS 自动释放文件句柄锁并在下一次发现时自动清扫僵尸文件
        childHost.kill("SIGKILL");
        await new Promise((resolve) => childHost.on("exit", resolve));

        const listAfterCrash = await nativeClient.runHostAppsAsync();
        assert.equal(listAfterCrash.length, 1);
        assert.equal(listAfterCrash[0].hostPort, localBoundPort);

        const hostsDir = path.join(TEST_RUNTIME_DIR, "hosts");
        const remainingFiles = fs.readdirSync(hostsDir).filter((f) => f.endsWith(".json"));
        assert.equal(remainingFiles.length, 1, "Crashed host JSON record must be automatically swept");
    } finally {
        if (childHost.exitCode === null && childHost.signalCode === null) {
            childHost.kill("SIGKILL");
        }
        nativeClient.destroy();
        hostRuntime.destroy();
    }
});

test("双向同步调用期间只执行同步反调，两端提交的独立异步任务等命令返回", { timeout: 10000 }, async (t) => {
    if (!fs.existsSync(hostUrl)) return skipMissing(t, "host/typescript/dist not built yet");
    const { runtimeHost: runtime } = await import(hostUrl);
    const opened = Promise.withResolvers();
    const completed = Promise.withResolvers();
    const trace = [];
    let color = 0;
    runtime.onOpen(opened.resolve);
    runtime.onTask((clientId, env) => {
        const reply = payload => runtime.reply({ clientId, taskId: env.id, seq: env.seq, payload });
        if (env.flag === 10) {
            color = 1;
            const payload = Uint8Array.of(2);
            runtime.taskAsync({ clientId, flag: 20, payload }, (_, result) => {
                completed.resolve([runtime.isInSyncWait(), result?.payload[0], result?.payload[1]]);
            });
            payload[0] = 99;
            const nested = runtime.taskSync({ clientId, flag: 21 });
            trace.push(["nested", nested?.payload[0], runtime.isInSyncWait()]);
            reply();
        } else if (env.flag === 11) {
            reply(Uint8Array.of(color));
        } else if (env.flag === 12) {
            color = env.payload[0];
            trace.push(["independent", color, runtime.isInSyncWait()]);
            reply();
        }
    });
    assert.ok(runtime.init({ hostType: "sync-dispatch" }));
    // 原生 Client 由一个 Node 环境独占，用独立进程模拟插件。
    const peer = spawn(process.execPath, ["--input-type=module", "-e", `
        const { RuntimeClient, RuntimeAdapter } = await import(${JSON.stringify(import.meta.resolve("@rapidlink/client"))});
        const client = new RuntimeClient();
        const adapter = new RuntimeAdapter();
        await client.init();
        adapter.onTask((env) => {
            const reply = payload => adapter.reply({ taskId: env.id, seq: env.seq, payload });
            if (env.flag !== 1) {
                return reply(Uint8Array.of(Number(adapter.isWaitingSync()), env.payload[0] ?? 0));
            }
            // 接到命令时插件还没有调用 sendSync，本端的等待深度为零。
            adapter.taskSync({ flag: 10 });
            const payload = Uint8Array.of(3);
            adapter.taskAsync({ flag: 12, payload })
                .then(result => process.send(!!result));
            payload[0] = 88;
            const color = adapter.taskSync({ flag: 11 })?.payload;
            reply(color);
        });
        await client.registerAdapterAsync(${runtime.hostInfo().hostPort}, adapter);
        process.send("ready");
    `], { stdio: ["ignore", "ignore", "inherit", "ipc"] });
    try {
        await once(peer, "message");
        const clientId = await opened.promise;
        const clientDone = once(peer, "message");
        const result = runtime.taskSync({ clientId, flag: 1 });
        assert.deepEqual(Object.keys(result).sort(), ["ctrl", "flag", "id", "payload", "seq", "type"]);
        assert.equal(result?.payload[0], 1);
        assert.deepEqual(trace, [["nested", 1, true]]);
        assert.deepEqual(await completed.promise, [false, 0, 2]);
        assert.equal((await clientDone)[0], true);
        assert.deepEqual(trace, [["nested", 1, true], ["independent", 3, false]]);
    } finally {
        if (peer.exitCode === null && peer.signalCode === null) {
            peer.kill();
            await once(peer, "exit");
        }
        runtime.destroy();
    }
});

test("快通道恢复延期帧时同步重入，后到帧不能越过已接收的帧", { timeout: 10000 }, async (t) => {
    if (!fs.existsSync(hostUrl)) return skipMissing(t, "host/typescript/dist not built yet");
    const { runtimeHost: runtime } = await import(hostUrl);
    const opened = Promise.withResolvers();
    runtime.onOpen(opened.resolve);
    assert.equal(runtime.init({ hostType: "fast-channel-fifo" }), true);
    const client = new ChannelClient();
    // 独立的插件负责同步应答，快通道发送端与 Host 共用主线程，精确控制三帧的发送时机。
    const port = runtime.hostInfo().hostPort;
    const peer = new Worker(`
        const { parentPort, workerData } = require("node:worker_threads");
        (async () => {
            const { ChannelClient } = await import(workerData.url);
            const client = new ChannelClient();
            await client.init();
            client.onTask((cid, env) => client.send(cid, {
                type: ${EnvelopeType.Response}, id: env.id, seq: env.seq, flag: env.flag,
            }));
            await client.connectChannelAsync(workerData.port);
            parentPort.postMessage("ready");
        })();
    `, { eval: true, workerData: { url: advancedBrowserUrl.href, port } });
    try {
        await once(peer, "message");
        const peerId = await opened.promise;
        await client.init();
        const { clientId } = await client.connectChannelAsync(port);
        assert.equal(client.isFastChannel(clientId), true);
        const send = flag => assert.ok(client.send(clientId, { type: EnvelopeType.Request, flag }) > 0);
        const callPeer = () => assert.ok(runtime.taskSync({ clientId: peerId, flag: 100 }));
        const seen = [];
        const done = Promise.withResolvers();
        runtime.onTask((_cid, env) => {
            try {
                seen.push(env.flag);
                if (env.flag === 1) {
                    // 此时 Host 已取走帧 2。嵌套调用会再次轮询，收取帧 3。
                    send(3);
                    callPeer();
                }
                if (seen.length === 3) done.resolve();
            } catch (error) {
                done.reject(error);
            }
        });
        send(1);
        callPeer(); // 进入同步等待前收取帧 1，将它延期到主循环。
        assert.deepEqual(seen, []);
        send(2);
        await done.promise;
        assert.deepEqual(seen, [1, 2, 3]);
    } finally {
        client.destroy();
        await peer.terminate();
        runtime.destroy();
    }
});

test("快速通道派发回调内销毁客户端后，新客户端仍可连接并收发", { timeout: 10000 }, async (t) => {
    if (!fs.existsSync(hostUrl)) return skipMissing(t, "host/typescript/dist not built yet");
    const { runtimeHost: runtime } = await import(hostUrl);
    const binding = loadNativeConnectionBinding();
    runtime.onTask((clientId, env) => {
        runtime.task({ clientId, flag: env.flag, payload: env.payload });
    });
    assert.equal(runtime.init({ hostType: "dispatch-lifetime" }), true);
    try {
        const port = runtime.hostInfo().hostPort;
        for (const round of [1, 2]) {
            binding.init();
            let activeId = 0;
            binding.onFastChannelState((id, active) => { activeId = active ? id : 0; });
            const clientId = await new Promise((resolve) => binding.bindChannel(port, resolve));
            assert.ok(clientId > 0);
            assert.equal(activeId, clientId);
            const received = new Promise((resolve) => {
                binding.onMsg(clientId, (data) => {
                    // 此时外层原生派发循环尚未退出。
                    binding.destroy();
                    resolve(data);
                });
            });
            const packet = encodeEnvelope({
                version: 1, type: EnvelopeType.Request, id: 1, flag: 0x5010,
                payload: new Uint8Array([round]),
            });
            assert.equal(binding.sendMsg(clientId, packet), true);
            assert.deepEqual(Array.from(decodeEnvelope(await received).payload), [round]);
            await new Promise((resolve) => setImmediate(resolve));
        }
    } finally {
        binding.destroy();
        runtime.destroy();
    }
});

function createBrowserSyncXhrMock() {
    let callCount = 0;
    let resetCount = 0;
    const workerCode = `
        const http = require("node:http");
        const { parentPort } = require("node:worker_threads");

        parentPort.on("message", ({ ctrlSab, replyPort, method, url, headers, body }) => {
            const ctrl = new Int32Array(ctrlSab);
            const finish = (msg) => {
                replyPort.postMessage(msg);
                replyPort.close();
                Atomics.store(ctrl, 0, 1);
                Atomics.notify(ctrl, 0, 1);
            };
            try {
                const parsed = new URL(url);
                const bodyBuf = body ?? Buffer.alloc(0);
                const req = http.request(
                    {
                        hostname: parsed.hostname,
                        port: Number(parsed.port),
                        path: parsed.pathname + parsed.search,
                        method,
                        headers: {
                            ...headers,
                            "Content-Length": String(bodyBuf.byteLength),
                        },
                    },
                    (res) => {
                        const chunks = [];
                        res.on("data", (chunk) => chunks.push(chunk));
                        res.on("end", () => {
                            finish({
                                ok: true,
                                status: res.statusCode ?? 0,
                                bytes: new Uint8Array(Buffer.concat(chunks)),
                            });
                        });
                    },
                );
                req.on("error", (err) => finish({ ok: false, error: String(err) }));
                if (bodyBuf.byteLength > 0) {
                    req.write(bodyBuf);
                }
                req.end();
            } catch (err) {
                finish({ ok: false, error: String(err) });
            }
        });
    `;
    const worker = new Worker(workerCode, { eval: true });
    worker.unref();

    class BrowserMainThreadSyncXHR {
        status = 0;
        responseText = "";
        #method = "GET";
        #url = "";
        #async = true;
        #mime = "";
        #headers = {};

        open(method, url, async = true) {
            this.#method = method;
            this.#url = url;
            this.#async = Boolean(async);
        }

        set responseType(_val) {
            if (!this.#async) {
                throw new Error("InvalidAccessError: responseType cannot be set on synchronous main-thread XHR");
            }
        }

        set timeout(_val) {
            if (!this.#async) {
                throw new Error("InvalidAccessError: timeout cannot be set on synchronous main-thread XHR");
            }
        }

        overrideMimeType(mime) {
            this.#mime = String(mime ?? "");
        }

        setRequestHeader(key, value) {
            this.#headers[key] = String(value);
        }

        send(body = null) {
            if (this.#async) {
                throw new Error("BrowserMainThreadSyncXHR only mocks async=false");
            }
            callCount++;
            if (this.#headers["X-RapidLink-Wheel-Reset"] === "1") {
                resetCount++;
            }
            const ctrlSab = new SharedArrayBuffer(4);
            const ctrl = new Int32Array(ctrlSab);
            const { port1, port2 } = new MessageChannel();
            const payload = body instanceof Uint8Array
                ? new Uint8Array(body.buffer, body.byteOffset, body.byteLength).slice()
                : null;
            worker.postMessage(
                {
                    ctrlSab,
                    replyPort: port2,
                    method: this.#method,
                    url: this.#url,
                    headers: this.#headers,
                    body: payload,
                },
                payload ? [port2, payload.buffer] : [port2],
            );
            Atomics.wait(ctrl, 0, 0, 15000);
            const received = receiveMessageOnPort(port1);
            port1.close();
            const result = received?.message;
            if (!result || !result.ok) {
                throw new Error(result?.error ?? "Synchronous XHR timed out");
            }
            this.status = result.status;
            const bytes = result.bytes;
            if (this.#mime.includes("x-user-defined")) {
                // 严格按 WHATWG x-user-defined 规范映射高字节至 U+F780..U+F7FF，验证客户端 & 0xff 二进制无损还原
                let out = "";
                for (let i = 0; i < bytes.byteLength; i++) {
                    const b = bytes[i];
                    out += String.fromCharCode(b >= 0x80 ? 0xf700 + b : b);
                }
                this.responseText = out;
            } else {
                this.responseText = Buffer.from(bytes).toString("utf8");
            }
        }
    }

    return {
        XMLHttpRequest: BrowserMainThreadSyncXHR,
        getCallCount: () => callCount,
        getResetCount: () => resetCount,
        dispose: () => worker.terminate(),
    };
}

test("浏览器端 HTTP Wheel 同步 RPC：256 字节全二进制保真、异步延迟挂起唤醒、三层嵌套双向同步及退出后 WebSocket 无缝衔接", async (t) => {
    if (!fs.existsSync(hostUrl)) {
        skipMissing(t, "host/typescript/dist not built yet");
        return;
    }

    if (typeof globalThis.WebSocket === "undefined") {
        const wsMod = await import("ws");
        globalThis.WebSocket = wsMod.WebSocket ?? wsMod.default;
    }

    const xhrEnv = createBrowserSyncXhrMock();
    const prevXhr = globalThis.XMLHttpRequest;
    globalThis.XMLHttpRequest = xhrEnv.XMLHttpRequest;

    const childCode = `
        const { runtimeHost: runtime } = await import(${JSON.stringify(hostUrl)});
        const enc = new TextEncoder();
        const dec = new TextDecoder();
        const uploads = [];

        runtime.on({
            onStream: (cid, env) => (${cancelStream})(runtime, cid, env),
            onTask: (cid, env) => {
                // 首批单向上传，尾批查询。只回传长度和首尾字节，避免生成大段响应文本。
                if (env.flag === 0x6001) {
                    uploads.push([env.payload.length, env.payload[0], env.payload.at(-1)]);
                    return;
                }
                if (env.flag === 0x6002) {
                    runtime.reply({ clientId: cid, taskId: env.id, seq: env.seq, payload: enc.encode(JSON.stringify(uploads)) });
                    return;
                }
                // 0x1001: 256 字节全二进制逐字节异或回显
                if (env.flag === 0x1001) {
                    const out = new Uint8Array(env.payload.length);
                    for (let i = 0; i < env.payload.length; i++) {
                        out[i] = env.payload[i] ^ 0xa5;
                    }
                    runtime.reply({ clientId: cid, taskId: env.id, seq: env.seq, flag: 0x1001, payload: out });
                    return;
                }
                // 0x1002: 延迟 60ms 异步回包，强制触发服务端 defer_http_response 长轮询挂起与唤醒
                if (env.flag === 0x1002) {
                    const text = dec.decode(env.payload);
                    setTimeout(() => {
                        runtime.reply({
                            clientId: cid,
                            taskId: env.id,
                            seq: env.seq,
                            flag: 0x1002,
                            payload: enc.encode("delayed:" + text),
                        });
                    }, 60);
                    return;
                }
                // 0x2002: 嵌套内层同步查询（在宿主自身处于 taskSync 阻塞等待栈时重入处理）
                if (env.flag === 0x2002) {
                    const innerArg = dec.decode(env.payload);
                    runtime.reply({
                        clientId: cid,
                        taskId: env.id,
                        seq: env.seq,
                        flag: 0x2002,
                        payload: enc.encode("inner-ok(" + innerArg + ")"),
                    });
                    return;
                }
                // 0x2001: 外层同步请求 -> 宿主反向发起 taskSync(0x3001) -> 收到回复后再推送单向通知(0x4001)并回复外层
                if (env.flag === 0x2001) {
                    const outerArg = dec.decode(env.payload);
                    const reverseRep = runtime.taskSync({
                        clientId: cid,
                        flag: 0x3001,
                        payload: enc.encode("ask-from-host:" + outerArg),
                    });
                    const reverseText = reverseRep ? dec.decode(reverseRep.payload) : "null";
                    runtime.task({
                        clientId: cid,
                        flag: 0x4001,
                        payload: enc.encode("before-outer-reply"),
                    });
                    runtime.reply({
                        clientId: cid,
                        taskId: env.id,
                        seq: env.seq,
                        flag: 0x2001,
                        payload: enc.encode("outer-done:" + reverseText),
                    });
                    return;
                }
                // 0x5001: 退出同步轮询后的常规 WebSocket 异步请求
                if (env.flag === 0x5001) {
                    runtime.reply({
                        clientId: cid,
                        taskId: env.id,
                        seq: env.seq,
                        flag: 0x5001,
                        payload: enc.encode("ws-async-ok"),
                    });
                }
            },
        });

        const ok = runtime.init({ hostType: "wheel-sync-host" });
        process.stdout.write(JSON.stringify({ ok, port: runtime.hostInfo()?.hostPort ?? 0 }) + "\\n");
        setInterval(() => {}, 1000);
    `;

    const childHost = spawn(process.execPath, ["--input-type=module", "-e", childCode], {
        env: { ...process.env, RAPIDLINK_RUNTIME_DIR: TEST_RUNTIME_DIR },
        stdio: ["ignore", "pipe", "inherit"],
    });

    const enc = new TextEncoder();
    const dec = new TextDecoder();
    const browserModule = await import(advancedBrowserUrl);
    const browserClient = new browserModule.ChannelClient();
    await browserClient.init();

    try {
        const hostBoot = await readHostInfo(childHost);
        assert.equal(hostBoot.ok, true);
        assert.ok(hostBoot.port >= HOST_PORT_START && hostBoot.port <= 65535);

        const conn = await browserClient.connectChannelAsync(hostBoot.port);
        assert.ok(conn.clientId > 0);
        assert.equal(conn.app?.hostType, "wheel-sync-host");

        await checkStreamCancellation(browserClient, conn.clientId);

        // 1. 验证 0x00..0xFF 全 256 字节二进制无损同步往返（sendRequestSync）
        const fullBinary = new Uint8Array(256);
        for (let i = 0; i < 256; i++) {
            fullBinary[i] = i;
        }
        const xorReply = browserClient.sendRequestSync(conn.clientId, 0x1001, fullBinary);
        assert.ok(xorReply !== null);
        assert.equal(xorReply.byteLength, 256);
        for (let i = 0; i < 256; i++) {
            assert.equal(xorReply[i], i ^ 0xa5);
        }

        // 2. 验证宿主延迟 60ms 异步回复（触发 FHttpWheelServer 长轮询挂起与唤醒）
        // 在真实回包之前插入同 ID 的旧回复和其他序号的取消，两者都不能结束本次等待。
        globalThis.XMLHttpRequest = class extends xhrEnv.XMLHttpRequest {
            send(body) {
                super.send(body);
                if (!body) return;
                const req = decodeEnvelope(body);
                const extra = (type, seq) => encodeEnvelope({ ...req, type, seq, ctrl: 0, payload: new Uint8Array() });
                const prefix = Buffer.concat([extra(EnvelopeType.Response, 0), extra(EnvelopeType.Cancel, 4)]);
                this.responseText = prefix.toString("latin1") + this.responseText;
            }
        };
        const delayedReply = browserClient.sendSync(conn.clientId, {
            type: EnvelopeType.Request,
            id: 0,
            seq: 3,
            flag: 0x1002,
            payload: enc.encode("hello-wheel"),
        });
        globalThis.XMLHttpRequest = xhrEnv.XMLHttpRequest;
        assert.ok(delayedReply !== null);
        assert.equal(delayedReply.seq, 3);
        assert.equal(dec.decode(delayedReply.payload), "delayed:hello-wheel");

        // 3. 验证三层双向嵌套同步：Browser sendSync(0x2001) -> Host taskSync(0x3001) -> Browser nested sendRequestSync(0x2002)
        const trace = [];
        const nestedListener = browserClient.onTask((cid, env) => {
            if (env.flag === 0x3001) {
                assert.equal(browserClient.isWaitingSync(), true);
                const askText = dec.decode(env.payload);
                trace.push(`onTask:0x3001:${askText}`);

                const nestedBytes = browserClient.sendRequestSync(cid, 0x2002, enc.encode("level3"));
                assert.ok(nestedBytes !== null);
                const nestedText = dec.decode(nestedBytes);
                trace.push(`nested:0x2002:${nestedText}`);

                const sentId = browserClient.send(cid, {
                    type: EnvelopeType.Response,
                    id: env.id,
                    flag: 0x3001,
                    payload: enc.encode(`browser-ans(${nestedText})`),
                });
                assert.ok(sentId > 0);
                return;
            }
            if (env.flag === 0x4001) {
                trace.push(`push:0x4001:${dec.decode(env.payload)}`);
            }
        });

        const nestedOuterReply = browserClient.sendSync(conn.clientId, {
            type: EnvelopeType.Request,
            id: 0,
            flag: 0x2001,
            payload: enc.encode("root"),
        });
        assert.ok(nestedOuterReply !== null);
        trace.push(`outer:0x2001:${dec.decode(nestedOuterReply.payload)}`);
        assert.equal(browserClient.isWaitingSync(), false);

        assert.deepEqual(trace, [
            "onTask:0x3001:ask-from-host:root",
            "nested:0x2002:inner-ok(level3)",
            "push:0x4001:before-outer-reply",
            "outer:0x2001:outer-done:browser-ans(inner-ok(level3))",
        ]);
        browserClient.off(nestedListener);
        assert.equal(xhrEnv.getResetCount(), 0, "纯同步嵌套不增加收尾请求");

        // 4. 验证同步轮询栈清空后自动退回常规 WebSocket 通道（不再产生任何 XHR 请求）
        const xhrBeforeWs = xhrEnv.getCallCount();
        assert.ok(xhrBeforeWs >= 4);

        const wsAsyncReply = await browserClient.sendAsync(conn.clientId, {
            type: EnvelopeType.Request,
            id: 0,
            ctrl: EnvelopeCtrl.ExpectReply,
            flag: 0x5001,
            payload: enc.encode("ping-ws"),
        });
        assert.ok(wsAsyncReply !== null);
        assert.equal(dec.decode(wsAsyncReply.payload), "ws-async-ok");
        assert.equal(xhrEnv.getCallCount(), xhrBeforeWs, "Normal async traffic after sendSync must use WebSocket only");

        // 单向 END 依赖同流 OPEN，两帧须一起走 Wheel。独立的异步请求留给 WebSocket。
        const stream = { type: EnvelopeType.Stream, ctrl: EnvelopeCtrl.Open, id: 30001, seq: 10003, flag: 0x7200 };
        function sendStreamInWheel(cid) {
            const pending = browserClient.sendAsync(cid, stream);
            assert.equal(browserClient.send(cid, { ...stream, ctrl: EnvelopeCtrl.End, seq: 10013 }), stream.id);
            return pending;
        }

        await t.test("反调中混用异步与嵌套同步，只在最外层重置，迟到回复无需再发同步请求", { timeout: 5000 }, async () => {
            let early, late, queued;
            const request = (flag, text) => ({ type: EnvelopeType.Request, flag, payload: enc.encode(text) });
            // 此序号由测试宿主保留不回复。在 Reset 响应中模拟一帧已经排队的流回复。
            globalThis.XMLHttpRequest = class extends xhrEnv.XMLHttpRequest {
                send(body) {
                    const before = xhrEnv.getResetCount();
                    super.send(body);
                    if (xhrEnv.getResetCount() !== before) {
                        const frame = encodeEnvelope({
                            ...stream, type: EnvelopeType.Response, ctrl: 0, payload: enc.encode("queued"),
                        });
                        this.responseText += Buffer.from(frame).toString("latin1");
                    }
                }
            };
            const listener = browserClient.onTask((cid, env) => {
                if (env.flag !== 0x3001) {
                    return;
                }
                early = browserClient.sendAsync(cid, request(0x2002, "early"));
                const nested = browserClient.sendSync(cid, request(0x2002, "nested"));
                assert.equal(xhrEnv.getResetCount(), 0);
                browserClient.send(cid, {
                    type: EnvelopeType.Response, id: env.id, seq: env.seq, flag: env.flag, payload: nested.payload,
                });
                queued = sendStreamInWheel(cid);
                late = browserClient.sendAsync(cid, request(0x1002, "late"));
            });
            const outer = browserClient.sendSync(conn.clientId, request(0x2001, "mixed"));
            globalThis.XMLHttpRequest = xhrEnv.XMLHttpRequest;
            browserClient.off(listener);
            assert.equal(dec.decode(outer.payload), "outer-done:inner-ok(nested)");
            assert.equal(xhrEnv.getResetCount(), 1);
            const calls = xhrEnv.getCallCount();
            const ping = browserClient.sendAsync(conn.clientId, request(0x5001, "ping"));
            const replies = await Promise.all([early, queued, late, ping]);
            assert.deepEqual(replies.map(r => dec.decode(r.payload)), [
                "inner-ok(early)", "queued", "delayed:late", "ws-async-ok",
            ]);
            assert.equal(xhrEnv.getCallCount(), calls, "重置后通过 WebSocket 接收回复");
        });

        await t.test("64 MiB 完整帧与嵌套请求分批上传，超限单帧在发出前拒绝", async () => {
            const limit = 64 * 1024 * 1024;
            const data = new Uint8Array(limit - 48 + 1);
            const before = xhrEnv.getCallCount();
            assert.equal(browserClient.sendSync(conn.clientId, {
                type: EnvelopeType.Request, flag: 0x6001, payload: data,
            }), null);
            assert.equal(xhrEnv.getCallCount(), before);

            const batches = [];
            globalThis.XMLHttpRequest = class extends xhrEnv.XMLHttpRequest {
                open(method, url, async) {
                    this.more = new URL(url).searchParams.get("more");
                    super.open(method, url, async);
                }
                send(body) {
                    super.send(body);
                    if (body?.byteLength) {
                        batches.push([body.byteLength, this.more, this.status]);
                    }
                }
            };
            const listener = browserClient.onTask((cid, env) => {
                if (env.flag !== 0x3001) {
                    return;
                }
                const payload = data.subarray(0, limit - 48);
                payload[0] = 7;
                payload[payload.length - 1] = 251;
                browserClient.send(cid, { type: EnvelopeType.Request, flag: 0x6001, payload });
                const result = browserClient.sendSync(cid, { type: EnvelopeType.Request, flag: 0x6002 });
                browserClient.send(cid, {
                    type: EnvelopeType.Response, id: env.id, seq: env.seq, flag: env.flag, payload: result.payload,
                });
            });
            try {
                const reply = browserClient.sendSync(conn.clientId, { type: EnvelopeType.Request, flag: 0x2001 });
                assert.equal(dec.decode(reply.payload), "outer-done:" + JSON.stringify([[limit - 48, 7, 251]]));
                assert.deepEqual(batches.slice(1, 3), [[limit, "1", 204], [48, null, 200]]);
                assert.equal(batches.filter(([, more]) => more !== null).length, 1);
            } finally {
                browserClient.off(listener);
                globalThis.XMLHttpRequest = xhrEnv.XMLHttpRequest;
            }
        });

        await t.test("单批 XHR 回传反调回复失败时，关闭故障连接并解除宿主同步等待", { timeout: 10000 }, async () => {
            for (const fault of ["HTTP 503", "网络异常", "响应截断"]) {
                const { clientId } = await browserClient.connectChannelAsync(hostBoot.port);
                const closed = [];
                const onClose = browserClient.onClose(cid => closed.push(cid));
                const onTask = browserClient.onTask((cid, env) => {
                    if (cid === clientId && env.flag === 0x3001) {
                        browserClient.send(cid, { type: EnvelopeType.Response, id: env.id, seq: env.seq, flag: env.flag });
                    }
                });
                let attempts = 0;
                globalThis.XMLHttpRequest = class extends xhrEnv.XMLHttpRequest {
                    send(body) {
                        // 首轮真实送达宿主，等宿主进入 taskSync 后只中断反调回复。
                        if (!body || decodeEnvelope(body)?.type !== EnvelopeType.Response) {
                            return super.send(body);
                        }
                        attempts++;
                        if (fault === "网络异常") {
                            throw new Error(fault);
                        }
                        this.status = fault === "HTTP 503" ? 503 : 200;
                        this.responseText = fault === "响应截断" ? "short" : "";
                    }
                };
                try {
                    const result = browserClient.sendSync(clientId, { type: EnvelopeType.Request, flag: 0x2001 });
                    assert.equal(result, null, fault);
                    assert.equal(attempts, 1, fault);
                    assert.equal(browserClient.isWaitingSync(), false, fault);
                    assert.deepEqual(closed, [], fault);
                    await Promise.resolve();
                    assert.deepEqual(closed, [clientId], fault);
                    const ping = await browserClient.sendAsync(conn.clientId, { type: EnvelopeType.Request, flag: 0x5001 });
                    assert.equal(dec.decode(ping.payload), "ws-async-ok", fault);
                } finally {
                    globalThis.XMLHttpRequest = xhrEnv.XMLHttpRequest;
                    browserClient.off(onTask);
                    browserClient.off(onClose);
                    browserClient.closeChannel(clientId);
                }
            }
        });

        await t.test("Reset 失败时保留已收到的同步结果，关闭对应连接并结束异步等待", { timeout: 5000 }, async () => {
            const other = await browserClient.connectChannelAsync(hostBoot.port);
            const closed = [];
            const onClose = browserClient.onClose(cid => closed.push(cid));
            let pending;
            const onTask = browserClient.onTask((cid, env) => {
                if (env.flag === 0x3001) {
                    browserClient.send(cid, { type: EnvelopeType.Response, id: env.id, seq: env.seq, flag: env.flag });
                    pending = sendStreamInWheel(cid);
                }
            });
            globalThis.XMLHttpRequest = class extends xhrEnv.XMLHttpRequest {
                setRequestHeader(key, value) {
                    if (key === "X-RapidLink-Wheel-Reset") {
                        throw new Error("Reset failed");
                    }
                    super.setRequestHeader(key, value);
                }
            };
            const outer = browserClient.sendSync(other.clientId, { type: EnvelopeType.Request, flag: 0x2001 });
            globalThis.XMLHttpRequest = xhrEnv.XMLHttpRequest;
            browserClient.off(onTask);
            assert.equal(dec.decode(outer.payload), "outer-done:");
            assert.deepEqual(closed, []);
            assert.equal(await pending, null);
            assert.deepEqual(closed, [other.clientId]);
            browserClient.off(onClose);
            const ping = await browserClient.sendAsync(conn.clientId, { type: EnvelopeType.Request, flag: 0x5001 });
            assert.equal(dec.decode(ping.payload), "ws-async-ok");
        });

        browserClient.closeChannel(conn.clientId);
    } finally {
        browserClient.destroy();
        if (childHost.exitCode === null && childHost.signalCode === null) {
            childHost.kill("SIGKILL");
        }
        if (prevXhr === undefined) {
            delete globalThis.XMLHttpRequest;
        } else {
            globalThis.XMLHttpRequest = prevXhr;
        }
        await xhrEnv.dispose();
    }
});
