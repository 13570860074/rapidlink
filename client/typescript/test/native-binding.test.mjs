import { envelopeProtoVersion } from "@rapidlink/envelope";
import { createClientWorker, skipMissing, startWorkerClient } from "./support.mjs";
import assert from "node:assert/strict";
import { once } from "node:events";
import { createServer } from "node:net";
import test from "node:test";
import { RuntimeClient } from "@rapidlink/client";
import { loadNativeConnectionBinding } from "@rapidlink/client/advanced";

test("首个 Worker 退出后，新的环境可以接管原生模块", async t => {
    const first = await startWorkerClient();
    if (first === "fallback") return skipMissing(t, "Native module not built");
    assert.equal(first, "native");
    assert.equal(await startWorkerClient(), "native");
});

test("并发 Worker 只有一个能占用原生模块，强制终止后能重新加载", { timeout: 15000 }, async t => {
    const workers = Array.from({ length: 4 }, () => createClientWorker(true));
    try {
        const results = await Promise.all(workers.map(async worker => (await once(worker, "message"))[0]));
        if (results.every(result => result === "fallback")) return skipMissing(t, "Native module not built");
        assert.equal(results.filter(result => result === "native").length, 1);
        assert.equal(results.filter(result => result === "ERR_RAPIDLINK_NATIVE_IN_USE").length, 3);
    } finally {
        await Promise.all(workers.map(worker => worker.terminate()));
    }
    assert.equal(await startWorkerClient(), "native");
});

test("多个 Runtime 共用原生模块时，销毁单个实例会归还它的同步缓冲槽", async t => {
    const first = new RuntimeClient();
    const second = new RuntimeClient();
    t.after(() => { first.destroy(); second.destroy(); });
    await Promise.all([first.init(), second.init()]);
    if (first.connectManager().readHostRegistryJson() === null) return skipMissing(t, "Native module not built");
    const allocate = client => client.connectManager().registerSyncBuffers(new Uint8Array(64), new Uint8Array(64));
    const a = allocate(first);
    const b = allocate(second);
    assert.ok(a > 0 && b > 0 && a !== b);
    second.connectManager().registerSyncBuffers(null, null, a);
    assert.notEqual(allocate(second), a, "其他实例不能注销本实例的槽位");
    first.destroy();
    assert.equal(allocate(second), a);
});

test("loads the ConnectManager-aligned native connection binding from the addon", { timeout: 5000 }, async (t) => {
    try {
        const binding = loadNativeConnectionBinding();
        assert.strictEqual(loadNativeConnectionBinding(), binding);
        assert.equal(binding.abiVersion(), 1);
        assert.equal(binding.envelopeVersion(), envelopeProtoVersion());
        for (const name of [
            "init",
            "destroy",
            "bindChannel",
            "closeChannel",
            "sendMsg",
            "sendSync",
            "onClose",
            "onMsg",
            "onFastChannelState",
            "runHostAppsString",
        ]) {
            assert.equal(typeof binding[name], "function", name);
        }
        binding.init();
        t.after(() => binding.destroy());
        assert.equal(binding.sendMsg(1, new Uint8Array([1, 2, 3])), false);
        assert.equal(binding.sendSync(1, new Uint8Array([1, 2, 3])), null);
        for (const name of [
            "sendHoststreamWait",
            "openSharedMemoryChannel",
            "closeSharedMemoryChannel",
            "onOpenSharedMemoryChannel",
            "onCloseSharedMemoryChannel",
            "hostTransport",
        ]) {
            assert.equal(binding[name], undefined, `${name} must remain internal or removed`);
        }

        for (const name of ["onMsg", "onClose"]) {
            const listenerId = binding[name](1, () => {});
            assert.equal(typeof listenerId, "number", `${name} should return a listener id`);
            assert.equal(binding[name](1, () => {}), listenerId, `${name} should replace only the JS callback`);
            assert.notEqual(binding[name](2, () => {}), listenerId, `${name} should isolate client subscriptions`);
            binding[name](1, null);
            binding[name](2, null);
        }

        binding.onFastChannelState(() => {});
        binding.onFastChannelState(null);

        // 无效端口必须由原生绑定回调报告失败，测试超时不能代替回调。
        const result = await new Promise((resolve) => {
            binding.bindChannel(0, (clientId, app) => {
                resolve({ clientId, app });
            }, true);
        });
        assert.deepEqual(result, { clientId: 0, app: null });
    } catch (error) {
        assert.match(String(error), /Native module not found: .*node_native_/);
        return skipMissing(t, "Native module not built");
    }
});

test("并发握手时对端断开或未响应，每次绑定只收到一次失败回调", { timeout: 5000 }, async (t) => {
    let binding;
    try {
        binding = loadNativeConnectionBinding();
    } catch (error) {
        assert.match(String(error), /Native module not found: .*node_native_/);
        return skipMissing(t, "Native module not built");
    }
    const sockets = [];
    const server = createServer((socket) => {
        sockets.push(socket);
        socket.on("error", (err) => {
            if (err?.code !== "ECONNRESET") throw err;
        });
        socket.resume();
        // 第一个连接主动断开，另外两个只接收数据，让客户端完成握手超时清理。
        if (sockets.length === 1) socket.end();
    });
    server.listen(0, "127.0.0.1");
    await once(server, "listening");
    binding.init();
    t.after(() => {
        binding.destroy();
        for (const socket of sockets) socket.destroy();
        server.close();
    });

    const results = [[], [], []];
    await Promise.all(results.map((calls) => new Promise((resolve) => {
        binding.bindChannel(server.address().port, (clientId, app) => {
            calls.push({ clientId, app });
            resolve();
        });
    })));
    assert.equal(sockets.length, 3);
    for (const calls of results) assert.deepEqual(calls, [{ clientId: 0, app: null }]);
});
