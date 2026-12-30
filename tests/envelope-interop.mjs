import assert from "node:assert/strict";
import { createRequire } from "node:module";
import { pathToFileURL } from "node:url";
import test from "node:test";
import * as local from "../envelope/typescript/dist/index.js";

// 从 Client 的依赖树解析已发布的包，避免本地构建掩盖 npm 与仓库不一致。
const resolveClient = createRequire(new URL("../client/typescript/package.json", import.meta.url));
const published = await import(pathToFileURL(resolveClient.resolve("@rapidlink/envelope")));

test("本地和 Client 安装的 Envelope V1 双向编解码一致", () => {
    assert.equal(local.envelopeHeaderSize(), 48);
    assert.equal(published.envelopeHeaderSize(), 48);
    const { Request, Response, Stream, Event, Cancel } = local.EnvelopeType;
    const { ExpectReply, Sync, Error: failure, Open } = local.EnvelopeCtrl;
    for (const [type, ctrl, seq] of [
        [Request, Sync | ExpectReply, 0],
        [Response, failure, 0],
        [Stream, Open, 1],
        [Event, ExpectReply, 2],
        [Cancel, 0, 2],
    ]) {
        const message = {
            type, ctrl, seq, id: 37, flag: 41, causalityId: 0xfedcba9876543210n,
            payload: Uint8Array.of(0, 255, 1),
        };
        const left = local.encodeEnvelope(message);
        const right = published.encodeEnvelope(message);
        assert.ok(left && right);
        assert.deepEqual(left, right);
        const a = published.decodeEnvelope(left);
        const b = local.decodeEnvelope(right);
        assert.ok(a && b);
        assert.deepEqual(a, b);
        assert.equal(a.causalityId, message.causalityId);
    }
});
