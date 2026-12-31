import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { once } from "node:events";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { hostUrl, readHostInfo, skipMissing } from "./support.mjs";
import { decodeEnvelope, EnvelopeCtrl, EnvelopeType, envelopeHeaderSize } from "@rapidlink/envelope";

const TEST_RUNTIME_DIR = fs.mkdtempSync(path.join(os.tmpdir(), "rapidlink-backpressure-"));
process.env.RAPIDLINK_RUNTIME_DIR = TEST_RUNTIME_DIR;

const { RuntimeClient } = await import("@rapidlink/client");
const { CreateFastChannelTask } = await import("@rapidlink/client/advanced");

test.after(() => {
    fs.rmSync(TEST_RUNTIME_DIR, { recursive: true, force: true });
});

function busyWaitMs(ms) {
    const deadline = Date.now() + ms;
    while (Date.now() < deadline) {
        // 故意阻塞事件循环，模拟插件主线程长时间计算
    }
}

test("创建共享内存通道的请求使用标准空对象", () => {
    const packet = decodeEnvelope(CreateFastChannelTask.buildEnvelope(1, 1));
    assert.equal(packet.flag, CreateFastChannelTask.kFlag);
    assert.deepEqual(JSON.parse(new TextDecoder().decode(packet.payload)), {});
});

test(
    "共享内存背压与双向写阻塞：超过旧 2 秒超时不丢包、不互锁、不断通道",
    { timeout: 30000 },
    async (t) => {
        if (!fs.existsSync(hostUrl)) {
            skipMissing(t, "host/typescript/dist not built yet");
            return;
        }

        const BIG_SIZE = 5 * 1024 * 1024;
        const childCode = `
            const { runtimeHost: runtime } = await import(${JSON.stringify(hostUrl)});
            const bigPayload = new Uint8Array(${BIG_SIZE});
            let timerStarted = false, timerFired = false;
            for (let i = 0; i < bigPayload.length; i++) {
                bigPayload[i] = i & 0xff;
            }
            runtime.on({
                onTask: (cid, env) => {
                    if (env.flag === 0x2005) {
                        if (!timerStarted) {
                            timerStarted = true;
                            setTimeout(() => { timerFired = true; }, 10);
                        }
                        runtime.reply({ clientId: cid, taskId: env.id, payload: Uint8Array.of(Number(timerFired)) });
                        return;
                    }
                    if (env.flag === 0x2006) {
                        const nested = runtime.taskSync({ clientId: cid, flag: 0x2007, payload: env.payload });
                        runtime.reply({ clientId: cid, taskId: env.id, payload: nested?.payload });
                        return;
                    }
                    if (env.flag === 0x2001) {
                        runtime.reply({ clientId: cid, taskId: env.id, seq: env.seq, payload: bigPayload });
                        return;
                    }
                    if (env.flag === 0x2003) {
                        for (let i = 0; i < 128; i++) {
                            runtime.task({ clientId: cid, flag: 0x2004, payload: Uint8Array.of(i) });
                        }
                        runtime.reply({ clientId: cid, taskId: env.id, seq: env.seq, payload: Uint8Array.of(128) });
                        return;
                    }
                    const out = new Uint8Array(env.payload.length + 1);
                    out.set(env.payload, 0);
                    out[env.payload.length] = env.flag & 0xff;
                    runtime.reply({ clientId: cid, taskId: env.id, seq: env.seq, payload: out });
                },
            });
            const ok = runtime.init({ hostType: "backpressure-test-host" });
            process.stdout.write(JSON.stringify({ ok, port: runtime.hostInfo()?.hostPort ?? 0 }) + "\\n");
            setInterval(() => {}, 1000);
        `;

        const childHost = spawn(process.execPath, ["--input-type=module", "-e", childCode], {
            env: { ...process.env, RAPIDLINK_RUNTIME_DIR: TEST_RUNTIME_DIR },
            stdio: ["ignore", "pipe", "inherit"],
        });

        const client = new RuntimeClient();
        try {
            const childInfo = await readHostInfo(childHost);
            assert.equal(childInfo.ok, true);
            assert.ok(childInfo.port > 0);

            await client.init();
            const conn = await client.connectChannelAsync(childInfo.port);
            const cid = conn.clientId;
            assert.equal(client.isFastChannel(cid), true);

            await t.test("持续同步查询期间宿主主循环仍能处理定时器", () => {
                const deadline = performance.now() + 2000;
                const empty = new Uint8Array();
                do {
                    const reply = client.sendRequestSync(cid, 0x2005, empty);
                    assert.equal(reply?.length, 1);
                    if (reply[0] === 1) return;
                } while (performance.now() < deadline);
                assert.fail("持续调用期间宿主定时器未执行");
            });

            await t.test("嵌套反调交替立即回复和延迟回复，退栈后继续收发", () => {
                const delay = new Int32Array(new SharedArrayBuffer(4));
                const listener = client.onTask((id, env) => {
                    if (env.flag !== 0x2007) return;
                    // 跨过宿主的 500µs 自旋期，期间不发送其他消息辅助唤醒。
                    if (env.payload[0] % 2) Atomics.wait(delay, 0, 0, 1);
                    client.send(id, { type: EnvelopeType.Response, id: env.id, seq: env.seq, payload: env.payload });
                });
                try {
                    for (let i = 0; i < 32; ++i) {
                        const reply = client.sendRequestSync(cid, 0x2006, Uint8Array.of(i));
                        assert.equal(reply?.[0], i);
                        assert.equal(client.isWaitingSync(), false);
                    }
                } finally {
                    client.off(listener);
                }
            });

            await t.test("慢客户端只读不发，连续通知与队尾回复仍按顺序送达", { timeout: 5000 }, async () => {
                const received = [];
                const listener = client.onTask((id, env) => {
                    if (id === cid && env.flag === 0x2004) {
                        received.push(env.payload[0]);
                        if (received.length % 8 === 0) {
                            busyWaitMs(3);
                        }
                    }
                });
                try {
                    const pending = client.sendAsync(cid, { type: EnvelopeType.Request, flag: 0x2003 });
                    // 让宿主填满首槽并退出自旋，之后不再向宿主发请求来驱动队列。
                    busyWaitMs(100);
                    const reply = await pending;
                    assert.equal(reply?.payload[0], 128);
                    assert.deepEqual(received, Array.from({ length: 128 }, (_, i) => i));
                    assert.equal(client.isFastChannel(cid), true);
                } finally {
                    client.off(listener);
                }
            });

            // 1. 触发宿主回复 5 MiB 大包，不 await，立即忙等让宿主写完第 1 片并阻塞在第 2 片
            const bigPromise = client.sendAsync(cid, {
                type: EnvelopeType.Request,
                ctrl: EnvelopeCtrl.ExpectReply,
                flag: 0x2001,
                payload: new Uint8Array([1]),
            });
            busyWaitMs(300);

            // 2. 在宿主阻塞写大包期间连续发送 4 条小请求，考验宿主 drainIncomingLocked
            const smallPromises = [];
            for (let i = 1; i <= 4; i++) {
                smallPromises.push(
                    client.sendAsync(cid, {
                        type: EnvelopeType.Request,
                        ctrl: EnvelopeCtrl.ExpectReply,
                        flag: 0x2002,
                        payload: new Uint8Array([i]),
                    }),
                );
            }

            // 3. 继续阻塞超过旧的 2 秒超时窗口
            busyWaitMs(2500);

            const [bigReply, ...smallReplies] = await Promise.all([bigPromise, ...smallPromises]);
            assert.ok(bigReply !== null, "5 MiB reply must not be dropped or time out");
            assert.equal(bigReply.payload.length, BIG_SIZE);
            for (const idx of [0, 1, 255, 1024 * 1024 - 1, 1024 * 1024, 3 * 1024 * 1024 + 123, BIG_SIZE - 1]) {
                assert.equal(bigReply.payload[idx], idx & 0xff, `mismatch at byte ${idx}`);
            }

            for (let i = 0; i < smallReplies.length; i++) {
                assert.ok(smallReplies[i] !== null, `small reply ${i + 1} must not be dropped`);
                assert.deepEqual(Array.from(smallReplies[i].payload), [i + 1, 0x02]);
            }

            // 4. 确认快速通道仍保持激活且后续同步 RPC 正常
            assert.equal(client.isFastChannel(cid), true);
            const syncReply = client.sendRequestSync(cid, 9, new Uint8Array([42]));
            assert.ok(syncReply !== null);
            assert.deepEqual(Array.from(syncReply), [42, 9]);

            // 回复包含 48 字节包头和一个附加字节，跨槽前后逐字节核对。
            const slotSize = 1024 * 1024;
            for (const frameSize of [slotSize - 1, slotSize, slotSize + 1, 2 * slotSize + 1]) {
                const data = new Uint8Array(frameSize - envelopeHeaderSize() - 1);
                for (let i = 0; i < data.length; ++i) data[i] = i % 251;
                const reply = client.sendRequestSync(cid, 9, data);
                assert.equal(reply?.length, data.length + 1);
                assert.deepEqual(reply.subarray(0, data.length), data);
                assert.equal(reply[data.length], 9);
            }
        } finally {
            client.destroy();
            if (childHost.exitCode === null && childHost.signalCode === null) {
                const exited = once(childHost, "exit");
                childHost.kill("SIGKILL");
                await exited;
            }
        }
    },
);
