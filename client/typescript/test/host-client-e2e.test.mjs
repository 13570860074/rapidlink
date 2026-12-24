import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";
import { EnvelopeCtrl, EnvelopeType } from "@opencax/envelope";

// 隔离测试宿主表目录
const TEST_RUNTIME_DIR = fs.mkdtempSync(path.join(os.tmpdir(), "rapidlink-e2e-"));
process.env.RAPIDLINK_RUNTIME_DIR = TEST_RUNTIME_DIR;

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const hostDistPath = path.resolve(__dirname, "../../../host/typescript/dist/opencax-runtime-host.js");

const {
    HOST_PORT_END,
    HOST_PORT_START,
    ScriptRuntime,
    WasmSabHub,
    registerLocalHost,
} = await import("../dist/index.js");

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

test("WASM 本地虚拟宿主注册、domain 隔离、hostData 动态同步与 SAB 握手通信", async () => {
    const hub = WasmSabHub.create({ maxClients: 2, chunkCapacity: 4096 });
    const reg = registerLocalHost({
        hostType: "wasm-cad-kernel",
        domain: "wasm-domain-a",
        hostData: JSON.stringify({ doc: "gearbox.step" }),
        hub,
    });

    const client = new ScriptRuntime();
    await client.init();
    try {
        // 不同 domain 严格隔离
        const emptyList = await client.runHostAppsAsync({ domain: "wasm-domain-b", scanRemotePorts: false });
        assert.equal(emptyList.length, 0);

        const found1 = await client.runHostAppsAsync({ domain: "wasm-domain-a", scanRemotePorts: false });
        assert.equal(found1.length, 1);
        assert.equal(found1[0].hostPort, reg.hostPort);
        assert.equal(found1[0].hostType, "wasm-cad-kernel");
        assert.equal(Buffer.from(found1[0].hostData).toString("utf8"), '{"doc":"gearbox.step"}');

        // 模拟 Worker 回传 host-meta 更新二进制元数据
        const binMeta = new Uint8Array([0x00, 0xaa, 0xbb, 0xff]);
        assert.equal(reg.setHostData(binMeta), true);
        const found2 = await client.runHostAppsAsync({ domain: "wasm-domain-a", scanRemotePorts: false });
        assert.deepEqual(Array.from(found2[0].hostData), [0x00, 0xaa, 0xbb, 0xff]);
    } finally {
        client.destroy();
        reg.dispose();
        hub.shutdown();
    }
});

test("12500..12529 循环判断端口占用顺延、每条 WebSocket 同端口 HTTP、Host <-> Host 互发现、浏览器发现与跨进程 64MB 共享内存同步/异步 RPC", async (t) => {
    if (!fs.existsSync(hostDistPath)) {
        t.skip("host/typescript/dist not built yet");
        return;
    }
    const { runtime: hostRuntime } = await import(hostDistPath);

    const domain = `e2e-dom-${process.pid}`;

    // 1. 故意先用第三方伪 HTTP 服务占住起始端口 12500，验证宿主循环判断端口已开启后自动顺延绑定后续端口，且浏览器仍可无感发现
    const occupier = http.createServer((_req, res) => {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end(JSON.stringify({ service: "third-party-unrelated-app" }));
    });
    await new Promise((resolve) => occupier.listen(HOST_PORT_START, "127.0.0.1", resolve));

    // 2. 启动一个独立子进程 Host，验证跳过 12500 绑定后续端口、真实双宿主并发在线、跨进程 64MB 共享内存 sendRequestSync 以及 SIGKILL 死文件自动清理
    const childCode = `
        const { runtime } = await import(${JSON.stringify(hostDistPath)});
        let openCount = 0;
        runtime.on({
            onOpen: () => { openCount++; },
            onTask: (cid, env) => {
                const out = new Uint8Array(env.payload.length + 1);
                out.set(env.payload, 0);
                out[env.payload.length] = env.flag & 0xff;
                runtime.reply({ clientId: cid, taskId: env.id, seq: env.seq, payload: out });
            },
        });
        const ok = runtime.init({
            hostType: "peer-cad-worker",
            domain: ${JSON.stringify(domain)},
            hostData: JSON.stringify({ role: "worker", activeFile: "wing.step" }),
        });
        process.stdout.write(JSON.stringify({ ok, port: runtime.boundPort(), pid: process.pid }) + "\\n");
        setInterval(() => {}, 1000);
    `;
    const childHost = spawn(process.execPath, ["--input-type=module", "-e", childCode], {
        env: { ...process.env, RAPIDLINK_RUNTIME_DIR: TEST_RUNTIME_DIR },
        stdio: ["ignore", "pipe", "inherit"],
    });
    const childInfo = await new Promise((resolve, reject) => {
        let buf = "";
        childHost.stdout.on("data", (d) => {
            buf += d.toString();
            const nl = buf.indexOf("\n");
            if (nl >= 0) resolve(JSON.parse(buf.slice(0, nl)));
        });
        childHost.on("error", reject);
    });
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
    assert.equal(
        hostRuntime.init({
            hostType: localHostType,
            domain,
            hostData: "initial-host-meta",
        }),
        true,
    );
    const localBoundPort = hostRuntime.boundPort();
    assert.ok(
        localBoundPort > HOST_PORT_START &&
        localBoundPort <= HOST_PORT_END &&
        localBoundPort !== childInfo.port,
    );

    const nativeClient = new ScriptRuntime();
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
        const peerHosts = hostRuntime.listHosts(domain);
        assert.equal(peerHosts.length, 2);
        assert.deepEqual(
            peerHosts.map((h) => h.hostPort).sort((a, b) => a - b),
            [localBoundPort, childInfo.port].sort((a, b) => a - b),
        );

        // 动态修改本进程 hostData 后立即同步到宿主表
        const updatedMeta = JSON.stringify({ activeFile: "turbine.prt", ready: true });
        assert.equal(hostRuntime.setHostData(updatedMeta), true);
        const listAfterUpdate = await nativeClient.runHostAppsAsync({ domain });
        assert.equal(listAfterUpdate.length, 2);
        const localEntry = listAfterUpdate.find((h) => h.hostPort === localBoundPort);
        assert.ok(localEntry);
        assert.equal(Buffer.from(localEntry.hostData).toString("utf8"), updatedMeta);
        assert.equal(localHostOpenEvents.length, 0, "Discovery must not trigger fake onOpen on Host");

        // 4. 模拟纯浏览器端（12500 被第三方占住时通过后续宿主同端口 HTTP 发现 + 纯 WebSocket 标准 JSON 握手 + 业务帧收发）
        if (typeof globalThis.WebSocket === "undefined") {
            const wsMod = await import("ws");
            globalThis.WebSocket = wsMod.WebSocket ?? wsMod.default;
        }
        const browserModule = await import("../dist/browser.js");
        const browserClient = new browserModule.ScriptRuntime();
        await browserClient.init();
        try {
            const browserDiscovered = await browserClient.runHostAppsAsync({ domain });
            assert.equal(browserDiscovered.length, 2);
            assert.equal(localHostOpenEvents.length, 0, "HTTP discovery must never trigger WebSocket onOpen");

            const wsConn = await browserClient.connectChannelAsync(localBoundPort);
            assert.ok(wsConn.clientId > 0);
            assert.equal(wsConn.app?.hostType, localHostType);
            assert.equal(Buffer.from(wsConn.app?.hostData ?? []).toString("utf8"), updatedMeta);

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

        // 5. Native Client 连接独立子进程 Host：自动升级 64MB Fast Track 共享内存 + 异步 sendAsync + 同步零拷贝 sendRequestSync
        const nativeConn = await nativeClient.connectChannelAsync(childInfo.port);
        assert.ok(nativeConn.clientId > 0);
        assert.equal(nativeConn.app?.hostPort, childInfo.port);
        assert.equal(nativeClient.isFastChannel(nativeConn.clientId), true);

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

        nativeClient.closeChannel(nativeConn.clientId);

        // 6. 模拟子进程 Host 异常崩溃（SIGKILL），验证 OS 自动释放文件句柄锁并在下一次发现时自动清扫僵尸文件
        childHost.kill("SIGKILL");
        await new Promise((resolve) => childHost.on("exit", resolve));

        const listAfterCrash = await nativeClient.runHostAppsAsync({ domain });
        assert.equal(listAfterCrash.length, 1);
        assert.equal(listAfterCrash[0].hostPort, localBoundPort);

        const hostsDir = path.join(TEST_RUNTIME_DIR, domain, "hosts");
        const remainingFiles = fs.readdirSync(hostsDir).filter((f) => f.endsWith(".json"));
        assert.equal(remainingFiles.length, 1, "Crashed host JSON record must be automatically swept");
    } finally {
        if (childHost.exitCode === null && childHost.signalCode === null) {
            childHost.kill("SIGKILL");
        }
        nativeClient.destroy();
        hostRuntime.destroy();
        await new Promise((resolve) => occupier.close(resolve));
    }
});
