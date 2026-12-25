import assert from "node:assert/strict";
import test from "node:test";
import { encodeEnvelope, EnvelopeCtrl, EnvelopeType } from "@rapidlink/envelope";
import { WasmSabChannel, WasmSabHub } from "../dist/index.js";

const { Stream, Response, Cancel } = EnvelopeType;
function frame(type, id, seq, payload = new Uint8Array()) {
    const ctrl = type === Stream ? EnvelopeCtrl.ExpectReply : EnvelopeCtrl.None;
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
        assert.equal(Atomics.load(hub.i32, base + 4), 0);
        hub.u8.set(chunk, hub.slotRepByteOffset(slot));
        Atomics.store(hub.i32, base + 5, chunk.length);
        Atomics.store(hub.i32, base + 4, 1);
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

test("同步等待收到匹配的取消直接返回 null，其他流的取消继续派发", t => {
    const { channel, frames, write } = fixture(t);
    const other = frame(Cancel, 101, 4);
    write(Buffer.concat([other, frame(Cancel, 101, 0)]));
    assert.equal(channel.sendSync(frame(Stream, 101, 7), 100), null);
    assert.deepEqual(frames, [other]);
});

test("同步等待仍返回精确匹配的回复", t => {
    const { channel, frames, write } = fixture(t);
    const other = frame(Response, 103, 7);
    const reply = frame(Response, 101, 7, Uint8Array.of(8, 9));
    write(Buffer.concat([other, reply]));
    assert.deepEqual(channel.sendSync(frame(Stream, 101, 7), 100), reply);
    assert.deepEqual(frames, [other]);
});
