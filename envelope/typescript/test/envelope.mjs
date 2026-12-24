import assert from "node:assert/strict";
import test from "node:test";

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

test("v1 32-byte aligned encoding round-trips opaque payloads and 53-bit id/seq", () => {
    const payload = Uint8Array.of(0xaa, 0xbb, 0xcc);
    const largeId = 0x00123456789abc;
    const input = {
        id: largeId,
        type: EnvelopeType.Request,
        ctrl: EnvelopeCtrl.ExpectReply,
        flag: 0x12345678,
        payload,
    };
    assert.equal(EEnvelopeProtoVersion.v1_0_0, 1);
    assert.equal(envelopeHeaderSize(), 32);
    assert.equal(envelopeHeaderSize(0), 32);
    assert.equal(envelopeHeaderSize(1), 32);
    assert.equal(envelopeHeaderSize(99), 0);
    const encoded = encodeEnvelope(input);
    assert.ok(encoded !== null);

    assert.deepEqual(encoded, Uint8Array.of(
        1, 0, 0, 0,
        EnvelopeType.Request, 0,
        EnvelopeCtrl.ExpectReply, 0,
        0xbc, 0x9a, 0x78, 0x56, 0x34, 0x12, 0x00, 0x00,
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
        flag: 0x12345678,
        payload,
    });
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
    assert.equal(decodeEnvelope(eventOpen)?.type, EnvelopeType.Event);
    assert.equal(decodeEnvelope(eventOpen)?.ctrl, EnvelopeCtrl.Open);

    const cancel = encodeEnvelope({
        id,
        type: EnvelopeType.Cancel,
        flag: 0,
        payload: new Uint8Array(),
    });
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
    new DataView(inconsistent.buffer).setUint32(28, 1, true);

    assert.equal(encodeEnvelope({ version: 2, id: 1, type: EnvelopeType.Request, flag: 0, payload: new Uint8Array() }), null);
    assert.equal(encodeEnvelope({ id: 0, type: EnvelopeType.Stream, flag: 0, payload: new Uint8Array() }), null);
    assert.equal(encodeEnvelope({ id: 0, type: EnvelopeType.Event, flag: 0, payload: new Uint8Array() }), null);
    assert.equal(encodeEnvelope({ id: 0, type: EnvelopeType.Cancel, flag: 0, payload: new Uint8Array() }), null);
    assert.equal(encodeEnvelope({ id: 1, type: EnvelopeType.Request, ctrl: EnvelopeCtrl.Open, flag: 0, payload: new Uint8Array() }), null);
    assert.equal(encodeEnvelope({ id: 1, type: EnvelopeType.Stream, ctrl: EnvelopeCtrl.Open | EnvelopeCtrl.End, flag: 0, payload: new Uint8Array() }), null);
    assert.equal(encodeEnvelope({ id: 1, type: EnvelopeType.Event, ctrl: EnvelopeCtrl.Open | EnvelopeCtrl.End, flag: 0, payload: new Uint8Array() }), null);
    assert.equal(encodeEnvelope({ id: 1, type: EnvelopeType.Request, ctrl: 0x0008, flag: 0, payload: new Uint8Array() }), null);
    for (const badFlag of [undefined, NaN, -1, 1.5, 0x100000000]) {
        assert.equal(encodeEnvelope({ id: 1, type: EnvelopeType.Request, flag: badFlag, payload: new Uint8Array() }), null);
        assert.equal(writeEnvelopeHeader(new Uint8Array(32), EnvelopeType.Request, 0, 1, 0, badFlag, 0), false);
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

    // 仅含 4 字节版本前缀但不足 v1 32 字节头部的截断帧：版本号可读，但解码与字段读取必须安全拒绝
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
    buf.set(payload, 32);
    assert.equal(
        writeEnvelopeHeader(buf, EnvelopeType.Response, EnvelopeCtrl.None, 777, 0, 100105, payload.byteLength),
        true,
    );
    const out = readEnvelopePayload(buf, 36, EnvelopeType.Response, 777);
    assert.ok(out !== null);
    assert.deepEqual(out, payload);
    assert.equal(readEnvelopePayload(buf, 36, EnvelopeType.Request, 777), null);
    assert.equal(readEnvelopePayload(buf, 36, EnvelopeType.Response, 778), null);
    assert.equal(readEnvelopePayload(buf, 35, EnvelopeType.Response, 777), null);
    assert.equal(readEnvelopePayload(buf, 37, EnvelopeType.Response, 777), null);
    assert.equal(writeEnvelopeHeader(new Uint8Array(16), EnvelopeType.Request, 0, 1, 0, 0, 0), false);
    assert.equal(writeEnvelopeHeader(buf, EnvelopeType.Request, 0, 1, 0, 0, 0, 2), false);
});
