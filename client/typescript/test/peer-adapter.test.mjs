import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { existsSync } from "node:fs";
import test from "node:test";
import { RuntimeAdapter, RuntimeClient, RuntimeEnvelopeCtrl } from "@rapidlink/client";
import { hostUrl, readHostInfo, skipMissing } from "./support.mjs";

test("双端适配器按连接分发，嵌套调用可复用视图，溢出和错误均只执行一次", { timeout: 10000 }, async t => {
    if (!existsSync(hostUrl)) return skipMissing(t, "host/typescript/dist not built yet");
    const child = spawn(process.execPath, ["--input-type=module", "-e", `
        import assert from "node:assert/strict";
        import { runtimeHost as host } from ${JSON.stringify(hostUrl.href)};
        assert.ok(host.init());
        let serial = 0;
        host.onOpen(id => {
            const peer = host.adapter(id);
            const marker = ++serial;
            let count = 0;
            assert.equal(peer, host.adapter(id));
            assert.equal(peer.clientId(), id);
            peer.onTask(msg => {
                const taskId = msg.id;
                if (msg.flag === 31) {
                    const items = host.eventEnvelopes(30);
                    const result = items.length === 1
                        ? peer.eventSync({ eventId: items[0].id, payload: Uint8Array.of(3) }).payload[0] : 0;
                    return peer.reply({ taskId, payload: Uint8Array.of(items.length, result) });
                }
                count++;
                if (msg.flag === 9) return peer.replyError({ taskId, payload: Uint8Array.of(99) });
                if (msg.flag === 8) return peer.reply({ taskId, payload: Uint8Array.of(marker, count) });
                const target = new Uint8Array(24).subarray(3, 12);
                const reply = peer.taskSync({ flag: 2, payload: msg.payload }, target);
                assert.equal(reply.payload.buffer === target.buffer, msg.payload.length <= target.length);
                peer.reply({ taskId, payload: reply.payload });
            });
            peer.onClose(() => queueMicrotask(() => {
                assert.equal(peer.clientId(), 0);
                assert.equal(host.adapter(id), null);
            }));
        });
        console.log(JSON.stringify(host.hostInfo()));
    `], { stdio: ["ignore", "pipe", "inherit"], timeout: 12000 });
    const client = new RuntimeClient();
    t.after(() => { client.destroy(); child.kill(); });
    const { hostPort } = await readHostInfo(child);
    await client.init();
    const a = new RuntimeAdapter(), b = new RuntimeAdapter();
    for (const peer of [a, b]) {
        peer.onTask(msg => peer.reply({ taskId: msg.id, payload: msg.payload }));
        assert.ok(await client.registerAdapterAsync(hostPort, peer));
    }
    const first = msg => msg.payload;
    const callback = a.subscribe(30, first);
    const other = a.subscribe(30, new Uint8Array(), () => Uint8Array.of(4));
    const probe = () => Array.from(a.taskSync({ flag: 31 }).payload);
    assert.deepEqual(probe(), [1, 4]);
    assert.ok(a.unsubscribe(other));
    assert.deepEqual(probe(), [1, 3]);
    assert.ok(a.unsubscribe(first));
    assert.equal(a.unsubscribe(callback), false);
    assert.deepEqual(probe(), [0, 0]);
    const buf = new Uint8Array(16).fill(77);
    const view = buf.subarray(4, 14);
    const reply = a.taskSync({ flag: 1, payload: Uint8Array.of(4, 3, 2, 1) }, view);
    assert.equal(reply.payload.buffer, buf.buffer);
    assert.equal(reply.payload.byteOffset, 4);
    assert.deepEqual(Array.from(buf.slice(3, 9)), [77, 4, 3, 2, 1, 77]);
    const large = new Uint8Array(70000).fill(5);
    const overflow = a.taskSync({ flag: 1, payload: large }, view);
    assert.deepEqual(Array.from(buf.slice(3, 9)), [77, 4, 3, 2, 1, 77]);
    assert.notEqual(overflow.payload.buffer, view.buffer);
    const error = a.taskSync({ flag: 9 }, view);
    assert.equal(error.payload.buffer, view.buffer);
    assert.ok(error.ctrl & RuntimeEnvelopeCtrl.Error);
    assert.equal(error.payload[0], 99);
    assert.deepEqual(overflow.payload, large);
    assert.deepEqual(Array.from((await b.taskAsync({ flag: 8 })).payload), [2, 1]);
    const own = a.taskSync({ flag: 8 });
    assert.deepEqual(Array.from(a.taskSync({ flag: 8 }).payload), [1, 5]);
    assert.deepEqual(Array.from(own.payload), [1, 4]);
});
