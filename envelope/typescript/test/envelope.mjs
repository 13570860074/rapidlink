import assert from "node:assert/strict";
import test from "node:test";
import { readFileSync } from "node:fs";

import {
    EEnvelopeProtoVersion,
    EnvelopeCtrl,
    EnvelopeType,
    decodeEnvelope,
    encodeEnvelope,
    envelopeHeaderSize,
    envelopePayloadCtrl,
    envelopePayloadFlag,
    envelopePayloadId,
    envelopePayloadLen,
    envelopePayloadSeq,
    envelopePayloadType,
    envelopePayloadVersion,
    envelopeProtoVersion,
    readEnvelopePayload,
    writeEnvelopeHeader,
} from "../dist/index.js";

test("v1 48-byte encoding round-trips opaque payloads and 53-bit id/seq", () => {
    const payload = Uint8Array.of(0xaa, 0xbb, 0xcc);
    const largeId = 0x00123456789abc;
    const input = {
        id: largeId,
        type: EnvelopeType.Request,
        ctrl: EnvelopeCtrl.ExpectReply,
        causalityId: 0xfedcba9876543210n,
        reserved: 0n,
        flag: 0x12345678,
        payload,
    };
    assert.equal(EEnvelopeProtoVersion.v1_0_0, 1);
    assert.equal(envelopeHeaderSize(), 48);
    assert.equal(envelopeHeaderSize(0), 48);
    assert.equal(envelopeHeaderSize(1), 48);
    assert.equal(envelopeHeaderSize(99), 0);
    const encoded = encodeEnvelope(input);
    assert.ok(encoded !== null);

    assert.deepEqual(encoded, Uint8Array.of(
        1, 0, 0, 0,
        1, 0,
        0x10, 0,
        0xbc, 0x9a, 0x78, 0x56, 0x34, 0x12, 0x00, 0x00,
        0, 0, 0, 0, 0, 0, 0, 0,
        0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe,
        0, 0, 0, 0, 0, 0, 0, 0,
        0x78, 0x56, 0x34, 0x12,
        3, 0, 0, 0,
        0xaa, 0xbb, 0xcc,
    ));
    assert.equal(envelopeProtoVersion(), EEnvelopeProtoVersion.v1_0_0);
    assert.equal(envelopePayloadVersion(encoded), 1);
    assert.equal(envelopePayloadType(encoded), EnvelopeType.Request);
    assert.equal(envelopePayloadCtrl(encoded), EnvelopeCtrl.ExpectReply);
    assert.equal(envelopePayloadId(encoded), largeId);
    assert.equal(envelopePayloadSeq(encoded), 0);
    assert.equal(envelopePayloadFlag(encoded), 0x12345678);
    assert.equal(envelopePayloadLen(encoded), payload.byteLength);
    assert.deepEqual(decodeEnvelope(encoded), {
        version: 1,
        type: EnvelopeType.Request,
        ctrl: EnvelopeCtrl.ExpectReply,
        id: largeId,
        seq: 0,
        causalityId: 0xfedcba9876543210n,
        reserved: 0n,
        flag: 0x12345678,
        payload,
    });
});

test("64-bit fields use unsigned bigint and are reset on buffer reuse", () => {
    const base = { type: EnvelopeType.Request, id: 1, flag: 0, payload: new Uint8Array() };
    const max = (1n << 64n) - 1n;
    const bytes = encodeEnvelope({ ...base, causalityId: max, reserved: max });
    assert.equal(decodeEnvelope(bytes).causalityId, max);
    assert.equal(decodeEnvelope(bytes).reserved, max);
    assert.equal(decodeEnvelope(bytes.subarray(0, 32)), null);
    assert.ok(writeEnvelopeHeader(bytes, EnvelopeType.Request, 0, 1, 0, 0, 0));
    assert.deepEqual(bytes.slice(24, 40), new Uint8Array(16));
    for (const invalid of [-1n, max + 1n, 123]) {
        assert.equal(encodeEnvelope({ ...base, causalityId: invalid }), null);
        assert.equal(encodeEnvelope({ ...base, reserved: invalid }), null);
    }
});

test("Sync requires ExpectReply and a request, stream or event", () => {
    const { Sync, ExpectReply, Open } = EnvelopeCtrl;
    assert.equal(Sync, 0x0008);
    assert.equal(ExpectReply, 0x0010);
    for (const type of [EnvelopeType.Request, EnvelopeType.Stream, EnvelopeType.Event]) {
        const ctrl = Sync | ExpectReply | (type === EnvelopeType.Request ? 0 : Open);
        const input = { type, id: 1, seq: 3, ctrl, flag: 0, payload: new Uint8Array() };
        const raw = encodeEnvelope(input);
        assert.equal(raw.length, 48);
        assert.deepEqual(raw.subarray(6, 8), Uint8Array.of(type === EnvelopeType.Request ? 0x18 : 0x19, 0));
        assert.equal(decodeEnvelope(raw).ctrl, ctrl);
        raw[6] &= ~ExpectReply;
        assert.equal(decodeEnvelope(raw), null);
        assert.equal(encodeEnvelope({ ...input, ctrl: Sync }), null);
        assert.equal(writeEnvelopeHeader(raw, type, Sync, 1, 3, 0, 0), false);
    }
    for (const type of [EnvelopeType.Response, EnvelopeType.Cancel]) {
        const input = { type, id: 1, ctrl: EnvelopeCtrl.None, flag: 0, payload: new Uint8Array() };
        const raw = encodeEnvelope(input);
        assert.ok(raw);
        assert.equal(encodeEnvelope({ ...input, ctrl: Sync | ExpectReply }), null);
        raw[6] = Sync | ExpectReply;
        assert.equal(decodeEnvelope(raw), null);
    }
});

test("stream frames and cancel frames encode/decode with 64-bit id/seq and 16-bit ctrl", () => {
    const id = 0x0001000000000007;
    const seq = 0x0002000000000009;
    const encoded = encodeEnvelope({
        id,
        seq,
        type: EnvelopeType.Stream,
        ctrl: EnvelopeCtrl.Open | EnvelopeCtrl.ExpectReply,
        flag: 2003,
        payload: Uint8Array.of(42),
    });
    const wrapped = new Uint8Array(encoded.byteLength + 5);
    wrapped.set(encoded, 3);
    const view = wrapped.subarray(3, 3 + encoded.byteLength);

    assert.equal(envelopePayloadVersion(view), 1);
    assert.equal(envelopePayloadType(view), EnvelopeType.Stream);
    assert.equal(envelopePayloadCtrl(view), EnvelopeCtrl.Open | EnvelopeCtrl.ExpectReply);
    assert.equal(envelopePayloadId(view), id);
    assert.equal(envelopePayloadSeq(view), seq);
    assert.equal(envelopePayloadFlag(view), 2003);
    assert.equal(envelopePayloadLen(view), 1);
    assert.deepEqual(decodeEnvelope(view), {
        version: 1,
        type: EnvelopeType.Stream,
        ctrl: EnvelopeCtrl.Open | EnvelopeCtrl.ExpectReply,
        id,
        seq,
        causalityId: 0n,
        reserved: 0n,
        flag: 2003,
        payload: Uint8Array.of(42),
    });

    const eventOpen = encodeEnvelope({
        id,
        seq,
        type: EnvelopeType.Event,
        ctrl: EnvelopeCtrl.Open,
        flag: 2004,
        payload: Uint8Array.of(99),
    });
    assert.deepEqual(eventOpen.subarray(4, 8), Uint8Array.of(4, 0, 1, 0));
    assert.equal(decodeEnvelope(eventOpen)?.type, EnvelopeType.Event);
    assert.equal(decodeEnvelope(eventOpen)?.ctrl, EnvelopeCtrl.Open);

    const cancel = encodeEnvelope({
        id,
        type: EnvelopeType.Cancel,
        flag: 0,
        payload: new Uint8Array(),
    });
    assert.deepEqual(cancel.subarray(4, 8), Uint8Array.of(5, 0, 0, 0));
    assert.equal(decodeEnvelope(cancel)?.type, EnvelopeType.Cancel);
    assert.equal(decodeEnvelope(cancel)?.id, id);
});

test("unsupported versions and invalid combinations are rejected", () => {
    const encoded = encodeEnvelope({
        version: 1,
        id: 1,
        type: EnvelopeType.Request,
        flag: 0,
        payload: new Uint8Array(),
    });
    const unsupported = encoded.slice();
    new DataView(unsupported.buffer).setUint32(0, 2, true);
    const inconsistent = encoded.slice();
    new DataView(inconsistent.buffer).setUint32(44, 1, true);

    assert.equal(encodeEnvelope({ version: 2, id: 1, type: EnvelopeType.Request, flag: 0, payload: new Uint8Array() }), null);
    assert.equal(encodeEnvelope({ id: 0, type: EnvelopeType.Stream, flag: 0, payload: new Uint8Array() }), null);
    assert.equal(encodeEnvelope({ id: 0, type: EnvelopeType.Event, flag: 0, payload: new Uint8Array() }), null);
    assert.equal(encodeEnvelope({ id: 0, type: EnvelopeType.Cancel, flag: 0, payload: new Uint8Array() }), null);
    // RESPONSE + EnvelopeCtrl.Error 应允许编解码
    const errReply = encodeEnvelope({ id: 777, seq: 5, type: EnvelopeType.Response, ctrl: EnvelopeCtrl.Error, flag: 100, payload: Uint8Array.of(0x45, 0x52, 0x52) });
    assert.ok(errReply !== null);
    assert.deepEqual(errReply.subarray(4, 8), Uint8Array.of(2, 0, 4, 0));
    const errDecoded = decodeEnvelope(errReply);
    assert.ok(errDecoded !== null);
    assert.equal(errDecoded.type, EnvelopeType.Response);
    assert.equal(errDecoded.ctrl, EnvelopeCtrl.Error);
    assert.equal(envelopePayloadCtrl(errReply), EnvelopeCtrl.Error);
    assert.deepEqual(errDecoded.payload, Uint8Array.of(0x45, 0x52, 0x52));

    assert.equal(encodeEnvelope({ id: 1, type: EnvelopeType.Request, ctrl: EnvelopeCtrl.Open, flag: 0, payload: new Uint8Array() }), null);
    assert.equal(encodeEnvelope({ id: 1, type: EnvelopeType.Request, ctrl: EnvelopeCtrl.Error, flag: 0, payload: new Uint8Array() }), null);
    assert.equal(encodeEnvelope({ id: 1, type: EnvelopeType.Stream, ctrl: EnvelopeCtrl.Error, flag: 0, payload: new Uint8Array() }), null);
    assert.equal(encodeEnvelope({ id: 1, type: EnvelopeType.Event, ctrl: EnvelopeCtrl.Error, flag: 0, payload: new Uint8Array() }), null);
    assert.equal(encodeEnvelope({ id: 1, type: EnvelopeType.Cancel, ctrl: EnvelopeCtrl.Error, flag: 0, payload: new Uint8Array() }), null);
    assert.equal(encodeEnvelope({ id: 1, type: EnvelopeType.Stream, ctrl: EnvelopeCtrl.Open | EnvelopeCtrl.End, flag: 0, payload: new Uint8Array() }), null);
    assert.equal(encodeEnvelope({ id: 1, type: EnvelopeType.Event, ctrl: EnvelopeCtrl.Open | EnvelopeCtrl.End, flag: 0, payload: new Uint8Array() }), null);
    assert.equal(encodeEnvelope({ id: 1, type: EnvelopeType.Request, ctrl: 0x0020, flag: 0, payload: new Uint8Array() }), null);
    for (const badFlag of [undefined, NaN, -1, 1.5, 0x100000000]) {
        assert.equal(encodeEnvelope({ id: 1, type: EnvelopeType.Request, flag: badFlag, payload: new Uint8Array() }), null);
        assert.equal(writeEnvelopeHeader(new Uint8Array(48), EnvelopeType.Request, 0, 1, 0, badFlag, 0), false);
    }
    for (const edgeFlag of [0, 0xffffffff]) {
        const edgeEncoded = encodeEnvelope({ id: 1, type: EnvelopeType.Request, flag: edgeFlag, payload: new Uint8Array() });
        assert.ok(edgeEncoded !== null);
        assert.equal(decodeEnvelope(edgeEncoded)?.flag, edgeFlag);
    }
    assert.equal(decodeEnvelope(unsupported), null);
    assert.equal(decodeEnvelope(inconsistent), null);
    const trailingExtra = new Uint8Array(encoded.byteLength + 2);
    trailingExtra.set(encoded, 0);
    assert.equal(decodeEnvelope(trailingExtra), null);

    // 仅含 4 字节版本前缀但不足 v1 48 字节头部的截断帧：版本号可读，但解码与字段读取必须安全拒绝
    const truncatedV1 = Uint8Array.of(1, 0, 0, 0, EnvelopeType.Request, 0, 0, 0);
    assert.equal(envelopePayloadVersion(truncatedV1), 1);
    assert.equal(envelopePayloadType(truncatedV1), 0);
    assert.equal(envelopePayloadCtrl(truncatedV1), 0);
    assert.equal(envelopePayloadId(truncatedV1), 0);
    assert.equal(envelopePayloadSeq(truncatedV1), 0);
    assert.equal(envelopePayloadFlag(truncatedV1), 0);
    assert.equal(envelopePayloadLen(truncatedV1), 0);
    assert.equal(decodeEnvelope(truncatedV1), null);
    assert.equal(readEnvelopePayload(truncatedV1), null);

    assert.equal(envelopePayloadVersion(unsupported), 2);
    assert.equal(envelopePayloadType(unsupported), 0);
    assert.equal(envelopePayloadCtrl(unsupported), 0);
    assert.equal(envelopePayloadId(unsupported), 0);
    assert.equal(envelopePayloadSeq(unsupported), 0);
    assert.equal(envelopePayloadFlag(unsupported), 0);
    assert.equal(envelopePayloadLen(unsupported), 0);
    assert.equal(envelopePayloadLen(new Uint8Array(3)), 0);
});

test("writeEnvelopeHeader and readEnvelopePayload zero-allocation fast path", () => {
    const buf = new Uint8Array(128);
    const payload = Uint8Array.of(0x11, 0x22, 0x33, 0x44);
    buf.set(payload, 48);
    assert.equal(
        writeEnvelopeHeader(buf, EnvelopeType.Response, EnvelopeCtrl.Error, 777, 0, 100105, payload.byteLength),
        true,
    );
    assert.deepEqual(readEnvelopePayload(buf, 52, EnvelopeType.Response, 777), payload);
    assert.equal(
        writeEnvelopeHeader(buf, EnvelopeType.Response, EnvelopeCtrl.None, 777, 0, 100105, payload.byteLength),
        true,
    );
    const out = readEnvelopePayload(buf, 52, EnvelopeType.Response, 777);
    assert.ok(out !== null);
    assert.deepEqual(out, payload);
    assert.equal(readEnvelopePayload(buf, 52, EnvelopeType.Request, 777), null);
    assert.equal(readEnvelopePayload(buf, 52, EnvelopeType.Response, 778), null);
    assert.equal(readEnvelopePayload(buf, 51, EnvelopeType.Response, 777), null);
    assert.equal(readEnvelopePayload(buf, 53, EnvelopeType.Response, 777), null);
    assert.equal(writeEnvelopeHeader(new Uint8Array(16), EnvelopeType.Request, 0, 1, 0, 0, 0), false);
    assert.equal(writeEnvelopeHeader(buf, EnvelopeType.Request, 0, 1, 0, 0, 0, 2), false);
});

test("id and seq getters never return rounded 64-bit values", () => {
    const max = Number.MAX_SAFE_INTEGER;
    const bytes = encodeEnvelope({ type: EnvelopeType.Stream, id: max, seq: max, flag: 0, payload: new Uint8Array() });
    assert.equal(envelopePayloadId(bytes), max);
    assert.equal(envelopePayloadSeq(bytes), max);
    for (const [offset, getter] of [[8, envelopePayloadId], [16, envelopePayloadSeq]]) {
        for (const value of [1n << 53n, (1n << 53n) + 1n, (1n << 64n) - 1n]) {
            const frame = bytes.slice();
            new DataView(frame.buffer).setBigUint64(offset, value, true);
            assert.equal(getter(frame), 0);
            assert.equal(decodeEnvelope(frame), null);
            assert.equal(readEnvelopePayload(frame), null);
        }
    }
});

test("shared v1 wire vectors decode and encode byte for byte", () => {
    const rows = readFileSync(new URL("../../tests/fixtures/v1.txt", import.meta.url), "utf8");
    for (const row of rows.split(/\r?\n/)) {
        if (!row || row.startsWith("#")) continue;
        const parts = row.split(/\s+/);
        const wire = Uint8Array.from(Buffer.from(parts.pop(), "hex"));
        const [name, type, ctrl, id, seq, cause, reserved, flag, payload] = parts;
        // 其余语言可无损读取 uint64，TypeScript 的 id 和 seq 只接受安全整数。
        if (name.startsWith("!") || name.startsWith("wide-")) {
            assert.equal(decodeEnvelope(wire), null, name);
            assert.equal(readEnvelopePayload(wire), null, name);
            continue;
        }
        const expected = {
            version: 1, type: Number(type), ctrl: Number(ctrl), id: Number(id), seq: Number(seq),
            causalityId: BigInt(cause), reserved: BigInt(reserved), flag: Number(flag),
            payload: Uint8Array.from(Buffer.from(payload === "-" ? "" : payload, "hex")),
        };
        assert.deepEqual(decodeEnvelope(wire), expected, name);
        assert.deepEqual(encodeEnvelope(expected), wire, name);
        const target = new Uint8Array(wire.length);
        assert.equal(encodeEnvelope(expected, target), target, name);
        assert.deepEqual(target, wire, name);
    }
});

test("encodeEnvelope grows only when needed and supports overlapping views", () => {
    const data = Uint8Array.from({ length: 150 }, (_, i) => i);
    const target = data.subarray(2);
    const input = { type: EnvelopeType.Request, id: 1, flag: 42, payload: target.subarray(0, 96) };
    const original = data.slice();
    const expected = encodeEnvelope(input);
    const grown = encodeEnvelope(input, target.subarray(0, 143));
    assert.deepEqual(grown, expected);
    assert.notEqual(grown.buffer, data.buffer);
    assert.equal(encodeEnvelope({ ...input, version: 0 }, target), null);
    assert.deepEqual(data, original);

    const frame = encodeEnvelope(input, target);
    assert.equal(frame.buffer, data.buffer);
    assert.equal(frame.byteOffset, target.byteOffset);
    assert.deepEqual(frame, expected);
    assert.deepEqual(decodeEnvelope(frame).payload, original.subarray(2, 98));
    assert.deepEqual(data.subarray(0, 2), original.subarray(0, 2));
    assert.deepEqual(target.subarray(144), original.subarray(146));
});
