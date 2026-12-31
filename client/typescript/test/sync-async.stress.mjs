/**
 * 构建 Host 和 Client 后，在 client/typescript 下单独运行，使用真实 Node 原生快通道。
 * node test/sync-async.stress.mjs wakeup 10000
 * node test/sync-async.stress.mjs reply-wakeup 10000
 * node test/sync-async.stress.mjs host-sync 1000
 * node test/sync-async.stress.mjs host-async 1000
 * node test/sync-async.stress.mjs plugin-ui 1000
 * 三种命令入口均须等本轮连续同步查询完成后，才执行独立的异步写入。
 */
import assert from "node:assert/strict";
import { once } from "node:events";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { isMainThread, parentPort, Worker, workerData } from "node:worker_threads";
import { EnvelopeCtrl, EnvelopeType } from "@rapidlink/envelope";
import { hostUrl } from "./support.mjs";

const COMMAND = 110, POST_BLUE = 111, SET_RED = 301, SET_BLUE = 302, READ = 303;
const mode = isMainThread ? process.argv[2] : workerData.mode;
const rounds = Number(process.argv[3] ?? 1000);
const red = 1, blue = 2;

function payload(reply) {
    assert.ok(reply, "未收到回复");
    if (reply.ctrl & EnvelopeCtrl.Error) assert.fail(new TextDecoder().decode(reply.payload));
    return reply.payload;
}

async function plugin() {
    const { ChannelClient } = await import("@rapidlink/client/advanced");
    const client = new ChannelClient();
    await client.init();
    const request = flag => ({ type: EnvelopeType.Request, flag });
    const sync = flag => payload(client.sendSync(id, request(flag)));
    function command() {
        const redReply = sync(SET_RED);
        // 反方向。Client 退出同步等待后不再查询 CAD，只能由 Host 的延期请求唤醒。
        if (mode === "reply-wakeup") return redReply;
        if (mode === "wakeup") {
            // 单独测延期发送。回复命令后只让这条请求出队，额外发消息可能掩盖漏通知。
            client.sendAsync(id, request(SET_BLUE)).then(reply => {
                payload(reply);
                parentPort.postMessage("done");
            });
            return Uint8Array.of(sync(READ)[0]);
        }
        return Uint8Array.of(sync(READ)[0], sync(READ)[0], sync(READ)[0]);
    }
    client.onTask((cid, env) => {
        assert.ok(env.flag === COMMAND || env.flag === POST_BLUE);
        let result;
        if (env.flag === COMMAND) {
            result = command();
        } else {
            // 在再次同步调用 CAD 前记录 Client 是否还在等待上一次同步查询。
            result = Uint8Array.of(Number(client.isWaitingSync()));
            sync(SET_BLUE);
        }
        assert.ok(client.send(cid, { type: EnvelopeType.Response, id: env.id, seq: env.seq, payload: result }));
    });
    const { clientId: id } = await client.connectChannelAsync(workerData.port);
    assert.ok(client.isFastChannel(id));
    parentPort.on("message", () => parentPort.postMessage(command()));
    parentPort.postMessage("ready");
}

async function run() {
    assert.ok(["wakeup", "reply-wakeup", "host-sync", "host-async", "plugin-ui"].includes(mode));
    assert.ok(Number.isSafeInteger(rounds) && rounds > 0);
    const { runtimeHost: host } = await import(hostUrl);
    const opened = Promise.withResolvers();
    let color, posted, peer, completed = 0, writes = 0, hostReentry = 0, clientReentry = 0;
    const sequences = {};
    const stats = () => ({ mode, completed, writes, hostReentry, clientReentry, sequences });
    async function waitFor(result) {
        let timer;
        const timeout = new Promise((_, reject) => {
            timer = setTimeout(() => {
                reject(new Error(`等待超过 5 秒 ${JSON.stringify({ ...stats(), color })}`));
            }, 5000);
        });
        try {
            return await Promise.race([result, timeout]);
        } finally {
            clearTimeout(timer);
        }
    }
    host.onOpen(opened.resolve);
    host.onTask((clientId, env) => {
        if (env.flag === SET_RED) {
            color = red;
            if (mode !== "wakeup") posted = host.taskAsync({ clientId, flag: POST_BLUE });
        } else if (env.flag === SET_BLUE) {
            color = blue;
            writes++;
            if (host.isInSyncWait()) hostReentry++;
        } else {
            assert.equal(env.flag, READ);
        }
        const returnColor = env.flag === READ || (mode === "reply-wakeup" && env.flag === SET_RED);
        assert.ok(host.reply({
            clientId, taskId: env.id, seq: env.seq,
            payload: returnColor ? Uint8Array.of(color) : undefined,
        }));
    });
    assert.ok(host.init({ hostType: "cad-sync-stress" }));
    try {
        peer = new Worker(new URL(import.meta.url), { workerData: { mode, port: host.hostInfo().hostPort } });
        const [ready] = await waitFor(once(peer, "message"));
        assert.equal(ready, "ready");
        const clientId = await waitFor(opened.promise);
        const command = { clientId, flag: COMMAND };
        for (; completed < rounds; completed++) {
            color = 0;
            posted = undefined;
            let reads;
            if (mode === "plugin-ui" || mode === "reply-wakeup") {
                const result = once(peer, "message");
                peer.postMessage("start");
                [reads] = await waitFor(result);
            } else if (mode === "host-async") {
                reads = payload(await waitFor(host.taskAsync(command)));
            } else {
                const done = mode === "wakeup" && once(peer, "message");
                reads = payload(host.taskSync(command));
                if (done) assert.deepEqual(await waitFor(done), ["done"]);
            }
            if (mode !== "wakeup") {
                const [waiting] = payload(await waitFor(posted));
                assert.ok(waiting === 0 || waiting === 1);
                clientReentry += waiting;
            }
            const key = reads.join("");
            sequences[key] = (sequences[key] ?? 0) + 1;
            assert.equal(key, mode === "wakeup" || mode === "reply-wakeup" ? "1" : "111");
            assert.equal(clientReentry, 0);
            assert.equal(hostReentry, 0);
            assert.equal(writes, completed + 1);
            assert.equal(color, blue);
        }
        console.log(stats());
    } finally {
        await peer?.terminate();
        host.destroy();
    }
}

if (isMainThread) {
    const dir = mkdtempSync(join(tmpdir(), "rapidlink-stress-"));
    process.env.RAPIDLINK_RUNTIME_DIR = dir;
    try {
        await run();
    } finally {
        rmSync(dir, { recursive: true, force: true });
    }
} else {
    await plugin();
}
