/**
 * 从 client/typescript 运行 node test/multi-host.stress.mjs [重叠轮数] [额外建连轮数]。
 * 独立进程协调四个原生 Host。跨插件回环时再接入第二个 RuntimeClient。
 * 独立同步调用与等待栈重叠时只能收到 Busy，不得进入监听器或留下延迟回调。
 */
import assert from "node:assert/strict";
import { fork } from "node:child_process";
import { once } from "node:events";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { setImmediate as nextTurn, setTimeout as delay } from "node:timers/promises";
import { EnvelopeType, EnvelopeCtrl } from "@rapidlink/envelope";
import { hostUrl } from "./support.mjs";

const types = ["acad2024", "acad2024", "acad2026", "revit"];
const ECHO = 10,
    NEST = 11,
    NEXT = 12,
    HOLD = 13,
    PENDING = 14;
const IMMEDIATE = 20,
    AWAIT = 21,
    ASYNC = 22,
    NOTICE = 23;
const CROSS_HOST = 30, CROSS_PLUGIN = 31, BACK_TO_FIRST = 32;
const request = (flag, payload, id) => ({ type: EnvelopeType.Request, flag, payload, id });
const bytes = (...values) => Uint8Array.of(...values);
const marker = (index, n) => bytes(index, n & 255, n >> 8);
const describe = (e) =>
    !e
        ? null
        : e.ctrl & EnvelopeCtrl.Error
          ? { error: new TextDecoder().decode(e.payload).split("\n")[0] }
          : { data: [...e.payload] };

async function hostProcess(index) {
    const { runtimeHost: host } = await import(hostUrl);
    let clientId, held, pending, asyncResult;
    let arrived = Promise.withResolvers();
    let pendingArrived = Promise.withResolvers();
    const respond = (e, payload) => host.reply({ clientId, taskId: e.id, seq: e.seq, payload });
    function release() {
        assert.ok(respond(held, bytes(index)));
        held = undefined;
        arrived = Promise.withResolvers();
    }
    host.onOpen((id) => {
        clientId = id;
    });
    host.onTask((cid, e) => {
        if (e.flag === CROSS_PLUGIN) {
            // B 收到 X 的请求后经新接入的 Y 反调 A。经过微任务的路径必须另起一条链。
            assert.notEqual(cid, clientId);
            const forward = () => {
                const result = host.taskSync({ clientId, flag: BACK_TO_FIRST, payload: bytes(index) });
                assert.equal(result?.ctrl, 0);
                assert.ok(host.reply({ clientId: cid, taskId: e.id, payload: result.payload }));
            };
            if (e.payload[0]) return Promise.resolve().then(forward);
            return forward();
        }
        assert.equal(cid, clientId);
        if (e.flag === HOLD) {
            held = e;
            // 此处的宿主可以独立到时回复，完全不依赖其他三个宿主的进展。
            if (e.payload[0]) setTimeout(release, e.payload[0]);
            arrived.resolve(true);
        } else if (e.flag === PENDING) {
            pending = e;
            pendingArrived.resolve(true);
        } else if (e.flag === NEST) {
            const result = host.taskSync({ clientId, flag: NEXT, payload: bytes(index) });
            assert.ok(result && !(result.ctrl & EnvelopeCtrl.Error));
            assert.ok(respond(e, bytes(index, ...result.payload)));
        } else {
            assert.equal(e.flag, ECHO);
            assert.ok(respond(e, bytes(index, ...e.payload)));
        }
    });
    assert.ok(host.init({ hostType: types[index] }));
    return {
        info: () => ({ port: host.hostInfo().hostPort, pid: process.pid, type: types[index] }),
        crossPlugin() {
            const x = host.listClients().find(c => c.clientId !== clientId);
            assert.ok(x);
            for (const deferred of [0, 1, 0]) {
                const result = host.taskSync({ clientId: x.clientId, flag: CROSS_HOST, payload: bytes(index, deferred) });
                assert.equal(result?.ctrl, 0);
                const expected = deferred ? bytes(EnvelopeCtrl.Error, ...new TextEncoder().encode("Busy")) : bytes(0, index);
                assert.deepEqual(result.payload, expected);
            }
            return { sameChain: 2, busyAfterAwait: 1 };
        },
        arrived: () => arrived.promise,
        pendingArrived: () => pendingArrived.promise,
        release,
        finishPending() {
            assert.ok(respond(pending, bytes(index)));
            pending = undefined;
            pendingArrived = Promise.withResolvers();
        },
        trigger(flag) {
            const send = (flag) => ({ clientId, flag, payload: bytes(index) });
            if (flag === ASYNC) asyncResult = host.taskAsync(send(ASYNC));
            if (flag === NOTICE) assert.ok(host.task(send(NOTICE)));
            // 同连接的同步请求还可确认前面的异步请求或单向通知已到达 Client。
            return describe(host.taskSync(send(flag === AWAIT ? AWAIT : IMMEDIATE)));
        },
        async asyncResult() {
            return describe(await asyncResult);
        },
        stop: () => host.destroy(),
    };
}

async function clientProcess() {
    const { RuntimeClient, RuntimeAdapter } = await import("@rapidlink/client");
    const { ChannelClient, RuntimeClientApplication } = await import("@rapidlink/client/advanced");
    const application = new RuntimeClientApplication();
    const client = new RuntimeClient(application);
    // 显式指定重复 ID 和读取借用缓冲区的用例直接走同一容器的通道接口。
    const channels = new ChannelClient(application);
    await client.init();
    const ids = [], adapters = [], trace = [];
    let pending;
    client.onClose(adapter => trace.push(["close", adapters.indexOf(adapter), channels.isWaitingSync()]));
    const onTask = (adapter, e) => {
        const index = adapters.indexOf(adapter);
        assert.equal(index, e.payload[0]);
        const reply = payload => adapter.reply({ taskId: e.id, seq: e.seq, payload });
        if (e.flag === CROSS_HOST) {
            const result = adapters[3].taskSync({ flag: CROSS_PLUGIN, payload: bytes(e.payload[1]) });
            assert.equal(result?.ctrl, 0);
            assert.ok(reply(result.payload));
            return;
        }
        if (e.flag === BACK_TO_FIRST) {
            const result = adapters[0].taskSync({ flag: ECHO });
            assert.ok(result);
            assert.ok(reply(bytes(result.ctrl, ...result.payload)));
            return;
        }
        if (e.flag === NEXT) {
            const last = index === 3;
            const result = channels.sendSync(
                ids[last ? 0 : index + 1],
                request(last ? ECHO : NEST, bytes(), last ? undefined : 90001),
            );
            assert.ok(result && !(result.ctrl & EnvelopeCtrl.Error));
            assert.ok(reply(result.payload));
            return;
        }
        const kind = { [IMMEDIATE]: "sync", [AWAIT]: "await", [ASYNC]: "async", [NOTICE]: "notice" }[e.flag];
        trace.push([kind, index, adapter.isWaitingSync()]);
        if (e.flag === NOTICE) return;
        if (e.flag === AWAIT || e.flag === ASYNC) {
            return Promise.resolve().then(() => {
                trace.push(["lateReply", index, !!reply(bytes(index))]);
            });
        }
        assert.ok(reply(bytes(index)));
    };
    const connect = async ({ type, pid, port }, index) => {
        const adapter = new RuntimeAdapter();
        adapter.onTask(e => onTask(adapter, e));
        adapters[index] = adapter;
        assert.ok(await client.registerAdapterAsync(port, adapter));
        const clientId = adapter.clientId();
        const app = adapter.hostInfo();
        assert.ok(clientId && app);
        assert.equal(client.findAdapter(clientId), adapter);
        assert.deepEqual([app.hostType, app.processId, app.hostPort], [type, pid, port]);
        ids[index] = clientId;
        return { type, pid, port, clientId, fastAtBind: adapter.isFastChannel() };
    };
    return {
        async connect(hosts) {
            const found = await client.runHostAppsAsync();
            for (const { type, pid, port } of hosts) {
                assert.equal(
                    found.filter((h) => h.processId === pid && h.hostPort === port && h.hostType === type).length,
                    1,
                );
            }
            const connections = await Promise.all(hosts.map(connect));
            assert.equal(new Set(ids).size, 4);
            assert.equal(client.adapters().length, 4);
            assert.ok(connections.every((c) => c.fastAtBind), "Expected four native fast channels at bind");
            return connections;
        },
        async firstCalls({ hosts, rounds, serial }) {
            const stats = {
                rounds,
                attempts: 0,
                bindFailed: 0,
                notFastAtBind: 0,
                nullWhenFast: 0,
                nullWhenSlow: 0,
                retryOk: 0,
            };
            const one = async ({ type, pid, port }, i) => {
                const { clientId, app } = await channels.connectChannelAsync(port);
                stats.attempts++;
                if (!clientId) {
                    stats.bindFailed++;
                    return 0;
                }
                const fast = channels.isFastChannel(clientId);
                if (!fast) stats.notFastAtBind++;
                const first = await channels.sendAsync(clientId, request(ECHO, bytes(i)));
                assert.deepEqual([app.hostType, app.processId, app.hostPort], [type, pid, port]);
                if (first === null) {
                    stats[fast ? "nullWhenFast" : "nullWhenSlow"]++;
                    // 只重试无副作用的回显，用原连接与同一入口核对结果。
                    await delay(25);
                    const retry = await channels.sendAsync(clientId, request(ECHO, bytes(i)));
                    assert.deepEqual(retry?.payload, bytes(i, i));
                    stats.retryOk++;
                } else {
                    assert.deepEqual(first.payload, bytes(i, i));
                }
                return clientId;
            };
            for (const adapter of adapters) adapter.close();
            adapters.length = 0;
            assert.equal(client.adapters().length, 0);
            ids.length = 0;
            for (let n = 0; n < rounds; n++) {
                const row = [];
                if (serial) {
                    for (const [i, h] of hosts.entries()) row.push(await one(h, i));
                } else {
                    row.push(...(await Promise.all(hosts.map(one))));
                }
                for (const id of row) if (id) channels.closeChannel(id);
                await delay(1);
                trace.length = 0;
            }
            return stats;
        },
        async traffic(n) {
            // 四个连接同时使用相同的业务 ID，通过返回的宿主编号和流水号核对每一帧。
            for (let k = 0; k < n; k++) {
                const jobs = ids.map((id, i) =>
                    channels
                        .sendAsync(id, request(ECHO, bytes(k, k >> 8), 2 * k + 1))
                        .then((r) => assert.deepEqual(r?.payload, marker(i, k))),
                );
                for (const [i, id] of ids.entries()) {
                    const payload = bytes(k, k >> 8);
                    const r =
                        k % 2
                            ? channels.sendRequestSync(id, ECHO, payload)
                            : channels.sendSync(id, request(ECHO, payload))?.payload;
                    assert.deepEqual(r, marker(i, k));
                }
                await Promise.all(jobs);
            }
            for (let k = 0; k < 100; k++) {
                const r = channels.sendSync(ids[0], request(NEST, bytes(), 90001));
                assert.deepEqual([...r.payload], [0, 1, 2, 3, 0]);
            }
            return { sync: 4 * n, async: 4 * n, nestedABCDtoA: 100 };
        },
        borrowed() {
            // 两个同版本宿主也共享该实例的快速回复缓冲区。
            const first = channels.sendRequestSync(ids[0], ECHO, bytes(42));
            const copy = first.slice();
            const second = channels.sendRequestSync(ids[1], ECHO, bytes(43));
            assert.deepEqual(copy, bytes(0, 42));
            assert.deepEqual(second, bytes(1, 43));
            return { copy: [...copy], firstAfterSecond: [...first], second: [...second] };
        },
        async hold({ i, ms, asyncWait = false }) {
            const req = request(HOLD, bytes(ms), 91001);
            const result = asyncWait ? await channels.sendAsync(ids[i], req) : channels.sendSync(ids[i], req);
            trace.push(["return", i, result?.payload[0] ?? null]);
        },
        async trace() {
            await nextTurn();
            return trace.splice(0);
        },
        pending() {
            pending = Promise.all(
                ids.map((id) =>
                    channels.sendAsync(id, request(PENDING, bytes(), 92001)).then((r) => r?.payload[0] ?? null),
                ),
            );
        },
        results: () => pending,
        async reconnect({ index, info }) {
            const old = ids[index];
            assert.equal(channels.sendSync(old, request(ECHO)), null);
            assert.equal(client.findAdapter(old), null);
            assert.equal(adapters[index].taskSync({ flag: ECHO }), null);
            const next = await connect(info, index);
            assert.notEqual(old, next.clientId);
            assert.ok(next.fastAtBind, "Expected native fast channel at reconnect");
            for (const [i, id] of ids.entries()) assert.deepEqual(channels.sendRequestSync(id, ECHO, bytes()), bytes(i));
            return next;
        },
        stop: () => client.destroy(),
    };
}

async function serve(api) {
    process.on("message", async ({ id, name, arg }) => {
        try {
            const value = await api[name](arg);
            process.send({ id, value });
            if (name === "stop") process.disconnect();
        } catch (e) {
            process.send({ id, error: e.stack });
        }
    });
    process.send({ id: 0, value: true });
}

const children = new Set();
async function start(role, index = 0) {
    const child = fork(new URL(import.meta.url), [role, String(index)]);
    children.add(child);
    const outstanding = new Map();
    let seq = 0;
    function wait(id, name) {
        return new Promise((resolve, reject) => {
            const timeout = name === "firstCalls" ? 120000 : 15000;
            const timer = setTimeout(() => reject(Error([role, index, name, "timeout"].join(" "))), timeout);
            outstanding.set(id, ({ error, value }) => {
                clearTimeout(timer);
                outstanding.delete(id);
                if (error) reject(Error(error));
                else resolve(value);
            });
        });
    }
    child.on("message", (m) => outstanding.get(m.id)?.(m));
    child.on("exit", () => {
        children.delete(child);
        for (const finish of outstanding.values()) finish({ error: role + " exited during request" });
    });
    await wait(0, "init");
    return {
        call(name, arg) {
            const answer = wait(++seq, name);
            child.send({ id: seq, name, arg });
            return answer;
        },
        async stop() {
            const done = once(child, "exit");
            await this.call("stop");
            const [code] = await done;
            assert.equal(code, 0);
        },
        async kill() {
            const done = once(child, "exit");
            assert.ok(child.kill("SIGKILL"));
            await done;
        },
    };
}

// 每 12 轮覆盖全部 4 × 3 种有序组合，其余两个宿主分别发异步请求和单向通知。
function roles(k) {
    const a = k % 4;
    const offset = Math.floor(k / 4) % 3;
    return [a, ...[0, 1, 2].map((i) => (a + 1 + ((offset + i) % 3)) % 4)];
}

// 两组只改变 Client 对 A 的调用入口。A 独立计时，其他宿主与 Client 之间直接通信。
async function overlap(hosts, client, rounds, asyncWait) {
    const ms = 20;
    const counts = {
        rounds,
        ms,
        waitingAtEntry: 0,
        handledBeforeA: 0,
        busy: 0,
        lateRepliesRejected: 0,
        syncReentry: 0,
        asyncReentry: 0,
        noticeReentry: 0,
    };

    for (let k = 0; k < rounds; k++) {
        const [a, b, c, d] = roles(k);
        const arrived = hosts[a].call("arrived");
        const hold = client.call("hold", { i: a, ms, asyncWait });
        await arrived;
        const [awaited, immediate, notice] = await Promise.all([
            hosts[b].call("trigger", AWAIT),
            hosts[c].call("trigger", ASYNC),
            hosts[d].call("trigger", NOTICE),
        ]);
        await hold;
        const deferred = await hosts[c].call("asyncResult");
        const trace = await client.call("trace");
        if (!k) counts.firstRound = { awaited, immediate, notice, deferred, trace };
        assert.deepEqual(deferred, { data: [c] });
        const end = trace.findIndex(([kind, i, v]) => kind === "return" && i === a && v === a);
        assert.ok(end >= 0);
        assert.equal(trace.filter(([kind]) => kind === "async").length, 1);
        assert.ok(trace.some(([kind, i, ok]) => kind === "lateReply" && i === c && ok));
        for (const [result, host, kind] of [[awaited, b, "await"], [immediate, c, "sync"], [notice, d, "sync"]]) {
            const entered = trace.findIndex(([k, i]) => k === kind && i === host);
            // 若 OS 调度使请求在 A 返回后才到达，允许在空闲时正常完成。
            if (result?.error) {
                assert.equal(asyncWait, false);
                assert.equal(result.error, "Busy");
                assert.equal(entered, -1);
                if (host === b) assert.ok(!trace.some(([k, i]) => k === "lateReply" && i === b));
                counts.busy++;
            } else {
                assert.deepEqual(result, { data: [host] });
                assert.ok(entered >= 0);
                if (entered < end) counts.handledBeforeA++;
                if (trace[entered][2]) counts.waitingAtEntry++;
                if (host === b) assert.ok(trace.some(([k, i, ok]) => k === "lateReply" && i === b && ok));
            }
        }
        for (const [kind, , value] of trace) {
            if (kind === "lateReply" && !value) counts.lateRepliesRejected++;
            if (kind === "sync" && value) counts.syncReentry++;
            if (kind === "async" && value) counts.asyncReentry++;
            if (kind === "notice" && value) counts.noticeReentry++;
        }
    }
    assert.equal(counts.asyncReentry, 0);
    assert.equal(counts.waitingAtEntry, 0);
    assert.equal(counts.syncReentry, 0);
    assert.equal(counts.lateRepliesRejected, 0);
    if (!asyncWait) assert.equal(counts.handledBeforeA, 0);
    return counts;
}

async function run(rounds, connectRounds) {
    const hosts = await Promise.all(types.map((_, i) => start("host", i)));
    const client = await start("client");
    const info = await Promise.all(hosts.map((h) => h.call("info")));
    const connections = await client.call("connect", info);
    const report = {
        platform: process.platform,
        arch: process.arch,
        node: process.version,
        connections,
        traffic: await client.call("traffic", 1000),
        borrowed: await client.call("borrowed"),
    };
    const baseline = await hosts[1].call("trigger", AWAIT);
    assert.deepEqual(baseline, { data: [1] });
    report.idle = { baseline, trace: await client.call("trace") };

    report.sendAsync = await overlap(hosts, client, rounds, true);
    report.sendSync = await overlap(hosts, client, rounds, false);
    report.disconnects = [];
    for (const victim of [1, 0]) {
        await client.call("pending");
        await Promise.all(hosts.map((h) => h.call("pendingArrived")));
        const hold = client.call("hold", { i: 0, ms: 0 });
        await hosts[0].call("arrived");
        await hosts[victim].kill();
        if (victim !== 0) await hosts[0].call("release");
        await hold;
        await Promise.all(hosts.map((h, i) => (i === victim ? undefined : h.call("finishPending"))));
        const results = await client.call("results");
        assert.deepEqual(
            results,
            types.map((_, i) => (victim === i ? null : i)),
        );
        const trace = await client.call("trace");
        assert.deepEqual(trace, [
            ["return", 0, victim === 0 ? null : 0],
            ["close", victim, false],
        ]);
        hosts[victim] = await start("host", victim);
        info[victim] = await hosts[victim].call("info");
        const next = await client.call("reconnect", { index: victim, info: info[victim] });
        report.disconnects.push({ victim, results, trace, next });
    }
    // A → X → B → Y → A，最后一跳从不同连接回到正在等待 X 的宿主。
    const second = await start("client");
    await second.call("connect", info);
    report.crossPlugin = await hosts[0].call("crossPlugin");
    await second.stop();
    if (connectRounds) {
        const options = { hosts: info, rounds: connectRounds };
        report.firstCalls = {
            parallel: await client.call("firstCalls", { ...options, serial: false }),
            serial: await client.call("firstCalls", { ...options, serial: true }),
        };
    }
    await client.stop();
    await Promise.all(hosts.map((h) => h.stop()));
    console.log(JSON.stringify(report, null, 2));
    // 保留失败现场和只读重试计数，但首发失败不能被后续重试掩盖。
    for (const [mode, stats] of Object.entries(report.firstCalls ?? {})) {
        assert.equal(stats.bindFailed, 0, mode + " bind failures");
        assert.equal(stats.notFastAtBind, 0, mode + " native fast channel not ready at bind");
        assert.equal(stats.nullWhenFast + stats.nullWhenSlow, 0, mode + " first call failures");
    }
}

const [role, idx] = process.argv.slice(2);
if (role === "host") await serve(await hostProcess(Number(idx)));
else if (role === "client") await serve(await clientProcess());
else {
    const dir = mkdtempSync(join(tmpdir(), "rapidlink-multi-"));
    process.env.RAPIDLINK_RUNTIME_DIR = dir;
    try {
        const n = Number(role ?? 120);
        assert.ok(Number.isSafeInteger(n) && n > 0);
        const connectRounds = Number(idx ?? 0);
        assert.ok(Number.isSafeInteger(connectRounds) && connectRounds >= 0);
        await run(n, connectRounds);
    } finally {
        await Promise.all(
            [...children].map(async (child) => {
                const done = once(child, "exit");
                child.kill("SIGKILL");
                await done;
            }),
        );
        rmSync(dir, { recursive: true, force: true });
    }
}
