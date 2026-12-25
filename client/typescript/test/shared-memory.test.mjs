import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { existsSync } from "node:fs";
import { createRequire } from "node:module";
import path from "node:path";
import { createInterface } from "node:readline";
import test from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";

// 构建好 runtime 与 node_native 后可执行本集成测试：
// node --test runtime/script/typescript/test/shared-memory.test.mjs
// 支持通过 RAPIDLINK_RUNTIME_LIBRARY、RAPIDLINK_NATIVE_ADDON 和 PYTHON 环境变量覆写产物路径。
const directory = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(directory, "../../../..");
const ECHO = 0x7f001001;
const EVENT_THEN_REPLY = 0x7f001002;
const EVENT = 0x7f001003;
const UNRELATED_REPLY_FIRST = 0x7f001004;
const DROP_REPLY = 0x7f001005;
const REGISTER_OBSERVERS = 0x7f001006;
const OBSERVE_MESSAGE = 0x7f001007;
const READ_OBSERVATIONS = 0x7f001008;
const delay = (milliseconds) => new Promise((resolve) => setTimeout(resolve, milliseconds));

function envelope(id, flag = ECHO, payload = Uint8Array.from([0, 255, 7, 128])) {
    const bytes = Buffer.alloc(17 + payload.length);
    bytes.writeUInt32LE(1, 0);
    bytes.writeUInt32LE(id, 4);
    bytes[8] = 1;
    bytes.writeUInt32LE(flag, 9);
    bytes.writeUInt32LE(payload.length, 13);
    bytes.set(payload, 17);
    return bytes;
}

function decode(bytes) {
    assert.ok(bytes instanceof Uint8Array, "Expected a complete reply packet");
    const data = Buffer.from(bytes);
    assert.ok(data.length >= 17);
    assert.equal(data.readUInt32LE(0), 1);
    assert.equal(data.readUInt32LE(13), data.length - 17);
    return { id: data.readUInt32LE(4), type: data[8], flag: data.readUInt32LE(9), payload: data.subarray(17) };
}

function assertEcho(bytes, request) {
    const reply = decode(bytes);
    assert.equal(reply.id, request.readUInt32LE(4));
    assert.equal(reply.type, 2);
    assert.deepEqual(reply.payload, request.subarray(17));
}

async function until(predicate, message, milliseconds = 5000) {
    const deadline = performance.now() + milliseconds;
    while (performance.now() < deadline) {
        const result = predicate();
        if (result) return result;
        await delay(5);
    }
    assert.fail(message);
}

function callbackResult(invoke, description) {
    return new Promise((resolve, reject) => {
        const timer = setTimeout(() => reject(new Error(`${description} did not finish`)), 6000);
        const finish = (value) => { clearTimeout(timer); resolve(value); };
        try { invoke(finish); } catch (error) { clearTimeout(timer); reject(error); }
    });
}

/** 启动独立 Python 测试宿主子进程并等待其 WebSocket 监听端口就绪 */
async function startHost(library) {
    const child = spawn(process.env.PYTHON || "python", [
        "-B", "-u", path.join(directory, "shared-memory-runtime-host.py"), library,
    ], { cwd: root, windowsHide: true, stdio: ["pipe", "pipe", "pipe"] });
    const records = [];
    let stderr = "";
    let failure = null;
    child.on("error", (error) => { failure = error; });
    child.stderr.on("data", (data) => { stderr += data; });
    const lines = createInterface({ input: child.stdout });
    lines.on("line", (line) => {
        try { records.push(JSON.parse(line)); } catch { /* 忽略非 JSON 的运行时诊断输出 */ }
    });
    const exited = new Promise((resolve) => child.once("exit", (code, signal) => resolve({ code, signal })));
    const find = (event, id) => {
        if (failure) throw failure;
        const error = records.find((entry) => entry.event === "callback-error");
        if (error) assert.fail(error.error);
        if (child.exitCode !== null) assert.fail(`Runtime host exited ${child.exitCode}: ${stderr}`);
        return records.find((entry) => entry.event === event && (id === undefined || entry.id === id));
    };
    try {
        const ready = await until(() => find("ready"), `Runtime host did not start: ${stderr}`, 10000);
        return {
            ...ready,
            find,
            processed: (taskId) => records.find((entry) => entry.event === "processed" && entry.taskId === taskId),
            command: (command) => child.stdin.write(`${JSON.stringify(command)}\n`),
            async stop() {
                // 宿主子进程将标准输入 EOF 视为优雅退出指令
                child.stdin.end();
                let timeout;
                const deadline = new Promise(resolve => { timeout = setTimeout(() => resolve(null), 5000); });
                const result = await Promise.race([exited, deadline]).finally(() => clearTimeout(timeout));
                if (result === null) {
                    child.kill();
                    await exited;
                    assert.fail(`Runtime host did not shut down: ${stderr}`);
                }
                assert.equal(result.code, 0, stderr);
                lines.close();
            },
        };
    } catch (error) {
        child.kill();
        lines.close();
        throw error;
    }
}

test("automatic shared-memory transport behind the connection-only binding", {
    skip: process.platform !== "win32" ? "The CAD-free host currently uses the Windows UI message pump" : false,
    timeout: 40000,
}, async (t) => {
    const arch = process.arch === "ia32" ? "x86" : process.arch;
    const library = process.env.RAPIDLINK_RUNTIME_LIBRARY || path.join(root, "bin/host/runtime", `runtime_win_${arch}_v1.0.0.dll`);
    const addon = process.env.RAPIDLINK_NATIVE_ADDON || path.join(directory, "../prebuilds", `node_native_win_${arch}_v1.0.0.node`);
    assert.ok(existsSync(library), `Build the current Runtime first: ${library}`);
    assert.ok(existsSync(addon), `Build the current native addon first: ${addon}`);
    const binding = createRequire(import.meta.url)(addon).connection;

    const host = await startHost(library);
    const messages = [];
    const disconnected = [];
    let onDisconnect = null;
    binding.init();
    const bind = async () => {
        const connection = await callbackResult((resolve) => binding.bindHostChannel(host.port,
            (clientId, app) => resolve({ clientId, app })), "WebSocket initialization and transport upgrade");
        assert.ok(connection.clientId > 0);
        assert.equal(connection.app?.processId, host.pid, "The connection must belong to this isolated Runtime host");
        assert.equal("sharedMemoryName" in connection.app, false, "Shared-memory details must not cross the binding API");
        const { clientId } = connection;
        binding.onHostMsg(clientId, (bytes) => messages.push({ clientId, ...decode(bytes) }));
        binding.onHostClose(clientId, () => {
            disconnected.push(clientId);
            onDisconnect?.(clientId);
        });
        return connection;
    };
    const replyFor = (connection, id) => messages.find((entry) => entry.clientId === connection.clientId && entry.type === 2 && entry.id === id);

    try {
        const first = await bind();
        await t.test("a bound connection immediately supports synchronous and asynchronous replies", async () => {
            const request = envelope(101);
            assertEcho(binding.sendHostWait(first.clientId, request, 2000), request);
            const asynchronous = envelope(102, ECHO, Buffer.from("bound connection"));
            assert.equal(binding.sendHostMsg(first.clientId, asynchronous), true);
            await until(() => replyFor(first, 102), "No asynchronous reply after transport upgrade");
            assert.deepEqual(replyFor(first, 102).payload, asynchronous.subarray(17));
        });

        await t.test("synchronous waits do not reenter JavaScript callbacks", async () => {
            const before = messages.length;
            const request = envelope(120, EVENT_THEN_REPLY, Buffer.from("event before synchronous reply"));
            assertEcho(binding.sendHostWait(first.clientId, request, 2000), request);
            assert.equal(messages.length, before, "Synchronous wait must not invoke any JavaScript message callback");
            await until(() => messages.some((entry) => entry.clientId === first.clientId && entry.type === 1 && entry.flag === EVENT), "The deferred asynchronous event was lost");
            assert.equal(messages.some((entry) => entry.clientId === first.clientId && entry.type === 2 && entry.id === 120), false, "The synchronous reply must be consumed exactly once");
            const asynchronous = envelope(125, ECHO, Buffer.from("asynchronous shared memory reply"));
            assert.equal(binding.sendHostMsg(first.clientId, asynchronous), true);
            await until(() => replyFor(first, 125), "No asynchronous shared-memory reply");
            assert.deepEqual(replyFor(first, 125).payload, asynchronous.subarray(17));
            const unrelated = envelope(130, UNRELATED_REPLY_FIRST);
            assertEcho(binding.sendHostWait(first.clientId, unrelated, 2000), unrelated);
            await until(() => replyFor(first, 131), "An unrelated reply should remain available for asynchronous dispatch");
            assert.equal(binding.sendHostWait(first.clientId, envelope(140, DROP_REPLY), 30), null);
        });

        await t.test("shared memory preserves opaque bytes and independently owned replies", async () => {
            const request = envelope(141, ECHO, Buffer.from([0, 255, 128, 0, 1, 17]));
            const retained = binding.sendHostWait(first.clientId, request, 2000);
            assertEcho(retained, request);
            const snapshot = Buffer.from(retained);
            const empty = envelope(142, ECHO, new Uint8Array());
            assertEcho(binding.sendHostWait(first.clientId, empty, 2000), empty);
            const large = envelope(143, ECHO, Buffer.alloc(1024 * 1024 - 17, 0xa5));
            assertEcho(binding.sendHostWait(first.clientId, large, 2000), large);
            assert.deepEqual(Buffer.from(retained), snapshot, "Later calls must not overwrite a previously returned reply");
        });

        await t.test("a request chunk can finish one envelope and contain the next", async () => {
            const a = envelope(193, ECHO, Buffer.from("first fragmented frame"));
            const b = envelope(194, ECHO, Buffer.from("second complete frame"));
            assert.ok(binding.sendHostMsg(first.clientId, a.subarray(0, 9)));
            assert.ok(binding.sendHostMsg(first.clientId, Buffer.concat([a.subarray(9), b])));
            await until(() => replyFor(first, 194), "Runtime did not finish the combined request chunk");
            const frames = messages.filter(entry => entry.clientId === first.clientId && [193, 194].includes(entry.id));
            assert.deepEqual(frames.map(frame => frame.id), [193, 194]);
            assert.deepEqual(frames.map(frame => frame.payload), [a.subarray(17), b.subarray(17)]);
        });

        await t.test("callbacks registered during runtime dispatch see the next task once per context", () => {
            for (const [id, flag] of [[196, REGISTER_OBSERVERS], [197, OBSERVE_MESSAGE]]) {
                const request = envelope(id, flag);
                assertEcho(binding.sendHostWait(first.clientId, request, 2000), request);
            }
            const report = decode(binding.sendHostWait(first.clientId, envelope(198, READ_OBSERVATIONS), 2000));
            assert.deepEqual(JSON.parse(report.payload.toString("utf8")), [[197, "first"], [197, "second"]]);
        });

        const second = await bind();
        await t.test("connections keep independent reply identities", async () => {
            const other = envelope(150, ECHO, Buffer.from("second connection"));
            assert.equal(binding.sendHostMsg(second.clientId, other), true);
            const request = envelope(150, ECHO, Buffer.from("first connection"));
            assertEcho(binding.sendHostWait(first.clientId, request, 2000), request);
            await until(() => replyFor(second, 150), "The other connection's reply was consumed by the waiter");
            assert.deepEqual(replyFor(second, 150).payload, other.subarray(17));
        });

        await t.test("a delayed transport upgrade still returns a usable connection", async () => {
            const id = "pause-open";
            host.command({ command: "pause", id, milliseconds: 1600 });
            await until(() => host.find("paused", id), "The Runtime host did not pause its UI dispatch");
            const fallback = await bind();
            await until(() => host.find("resumed", id), "The Runtime host did not resume UI dispatch");
            await delay(80);
            const request = envelope(170);
            assertEcho(binding.sendHostWait(fallback.clientId, request, 2000), request);
            binding.closeHostChannel(fallback.clientId);
        });

        await t.test("closing one host only emits its own lifecycle event", async () => {
            binding.closeHostChannel(first.clientId);
            await until(() => disconnected.includes(first.clientId), "The closed host did not emit Close");
            assert.equal(disconnected.includes(second.clientId), false);
            const request = envelope(180);
            assertEcho(binding.sendHostWait(second.clientId, request, 2000), request);
            binding.closeHostChannel(second.clientId);
        });

        binding.destroy();
        await t.test("ScriptRuntime ConnectManager exposes only connection messaging", async () => {
            const { scriptRuntime } = await import(pathToFileURL(path.join(root, "runtime/script/typescript/dist/index.js")).href);
            const connect = scriptRuntime.application().connectManager();
            await connect.init();
            let clientId = 0;
            try {
                const connection = await callbackResult((resolve) => connect.bindHostChannel(host.port,
                    (id, app) => resolve({ clientId: id, app })), "Engine connection and transport upgrade");
                clientId = connection.clientId;
                assert.ok(clientId > 0);
                assert.equal(connection.app?.processId, host.pid);
                assert.equal("sharedMemoryName" in connection.app, false);
                assert.equal(connect.hostTransport, undefined);
                assert.equal(connect.openSharedMemoryChannel, undefined);
                const request = envelope(190, ECHO, Buffer.from("Engine communications layer"));
                assertEcho(connect.sendHostWait(clientId, request, 2000), request);
                connect.closeHostChannel(clientId);
            } finally {
                if (clientId) connect.closeHostChannel(clientId);
                connect.destroy();
            }
        });

        await t.test("a blocking wait observes WebSocket disconnect without invoking JavaScript callbacks", async () => {
            binding.init();
            let disconnects = 0;
            onDisconnect = () => { disconnects++; };
            const connection = await bind();
            host.command({ command: "stop-after", id: "disconnect-wait", milliseconds: 100 });
            await until(() => host.find("stop-armed", "disconnect-wait"), "Runtime host did not arm its delayed shutdown");
            const start = performance.now();
            assert.equal(binding.sendHostWait(connection.clientId, envelope(200, DROP_REPLY), 5000), null);
            assert.ok(performance.now() - start < 2000, "Disconnect must finish the wait before its five-second timeout");
            assert.equal(disconnects, 0, "The blocking wait must defer lifecycle callbacks");
            await until(() => disconnects === 1, "The deferred disconnect callback was not delivered");
        });
    } finally {
        binding.destroy();
        await host.stop();
    }
});
