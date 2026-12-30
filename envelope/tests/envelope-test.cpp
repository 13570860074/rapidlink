#include "envelope.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>

#define CHECK(cond)                                                               \
    do                                                                            \
    {                                                                             \
        if (!(cond))                                                              \
        {                                                                         \
            std::fprintf(stderr, "CHECK failed (%s:%d): %s\n", __FILE__, __LINE__, #cond); \
            std::abort();                                                         \
        }                                                                         \
    } while (0)

// 用独立的数值校验线格式，防止编解码双方同时改错仍能往返。
static_assert(ENVELOPE_MESSAGE_EVENT == 4 && ENVELOPE_MESSAGE_CANCEL == 5, "V1 message types changed");
static_assert(ENVELOPE_CTRL_ERROR == 0x0004 && ENVELOPE_CTRL_SYNC == 0x0008 &&
              ENVELOPE_CTRL_EXPECT_REPLY == 0x0010, "V1 control bits changed");

int main()
{
    const uint8_t payload[] = {0xaa, 0xbb, 0xcc};
    envelope_t input = {};
    input.version = envelope_proto_version();
    input.type = ENVELOPE_MESSAGE_REQUEST;
    input.ctrl = ENVELOPE_CTRL_EXPECT_REPLY;
    input.id = UINT64_C(0x00123456789abcde);
    input.seq = 0ULL;
    input.causalityId = UINT64_C(0xfedcba9876543210);
    input.reserved = UINT64_MAX;
    input.flag = 0x12345678U;
    input.payload = payload;
    input.payloadLen = sizeof(payload);

    uint8_t *encoded = nullptr;
    uint32_t written = 0U;
    CHECK(envelope_encode(&input, encoded, &written) == ENVELOPE_TRUE);
    const uint32_t headerSize = envelope_header_size(input.version);
    CHECK(headerSize == 48U);
    CHECK(envelope_header_size(0U) == 48U);
    CHECK(envelope_header_size(99U) == 0U);
    CHECK(written == headerSize + sizeof(payload));
    CHECK(encoded[4] == 1 && encoded[5] == 0 && encoded[6] == 0x10 && encoded[7] == 0);
    CHECK(envelope_payload_version(encoded, written) == input.version);
    CHECK(envelope_payload_type(encoded, written) == input.type);
    CHECK(envelope_payload_ctrl(encoded, written) == input.ctrl);
    CHECK(envelope_payload_id(encoded, written) == input.id);
    CHECK(envelope_payload_seq(encoded, written) == input.seq);
    CHECK(envelope_payload_causality_id(encoded, written) == input.causalityId);
    CHECK(envelope_payload_causality_id(encoded, headerSize - 1U) == 0ULL);
    CHECK(envelope_payload_causality_id(nullptr, written) == 0ULL);
    CHECK(envelope_payload_flag(encoded, written) == input.flag);
    CHECK(envelope_payload_len(encoded, written) == sizeof(payload));

    // 复用已有缓冲区（容量足够时不重新分配）
    uint8_t *reusedPtr = encoded;
    uint32_t reusedLen = written;
    CHECK(envelope_encode(&input, encoded, &reusedLen) == ENVELOPE_TRUE);
    CHECK(encoded == reusedPtr);
    CHECK(reusedLen == written);

    envelope_t output = {};
    CHECK(envelope_decode(encoded, written, &output) == ENVELOPE_TRUE);
    CHECK(output.version == input.version);
    CHECK(output.type == input.type);
    CHECK(output.ctrl == input.ctrl);
    CHECK(output.id == input.id);
    CHECK(output.seq == input.seq);
    CHECK(output.causalityId == input.causalityId);
    CHECK(output.reserved == input.reserved);
    CHECK(output.flag == input.flag);
    CHECK(output.payloadLen == input.payloadLen);
    CHECK(output.payload[0] == payload[0]);
    CHECK(output.payload[2] == payload[2]);

    // 流式开流帧（OPEN | EXPECT_REPLY）往返编解码（含 64 位 id/seq）
    envelope_t streamOpen = {};
    streamOpen.version = envelope_proto_version();
    streamOpen.type = ENVELOPE_MESSAGE_STREAM;
    streamOpen.ctrl = ENVELOPE_CTRL_OPEN | ENVELOPE_CTRL_EXPECT_REPLY;
    streamOpen.id = UINT64_C(0x0001000000000007);
    streamOpen.seq = UINT64_C(0x0002000000000009);
    streamOpen.flag = 2003U;
    streamOpen.payload = payload;
    streamOpen.payloadLen = sizeof(payload);
    reusedLen = written;
    CHECK(envelope_encode(&streamOpen, encoded, &reusedLen) == ENVELOPE_TRUE);
    CHECK(envelope_payload_id(encoded, reusedLen) == streamOpen.id);
    CHECK(envelope_payload_seq(encoded, reusedLen) == streamOpen.seq);
    CHECK(envelope_payload_causality_id(encoded, reusedLen) == 0ULL);
    CHECK(envelope_decode(encoded, reusedLen, &output) == ENVELOPE_TRUE);
    CHECK(output.causalityId == 0 && output.reserved == 0);
    CHECK(output.type == ENVELOPE_MESSAGE_STREAM);
    CHECK(output.ctrl == (ENVELOPE_CTRL_OPEN | ENVELOPE_CTRL_EXPECT_REPLY));
    CHECK(output.id == streamOpen.id);
    CHECK(output.seq == streamOpen.seq);

    // 事件帧（OPEN / EXPECT_REPLY / END）
    envelope_t eventFrame = streamOpen;
    eventFrame.type = ENVELOPE_MESSAGE_EVENT;
    eventFrame.ctrl = ENVELOPE_CTRL_OPEN;
    reusedLen = written;
    CHECK(envelope_encode(&eventFrame, encoded, &reusedLen) == ENVELOPE_TRUE);
    CHECK(envelope_decode(encoded, reusedLen, &output) == ENVELOPE_TRUE);
    CHECK(output.type == ENVELOPE_MESSAGE_EVENT);
    CHECK(output.ctrl == ENVELOPE_CTRL_OPEN);

    // 取消帧
    envelope_t cancel = {};
    cancel.version = envelope_proto_version();
    cancel.type = ENVELOPE_MESSAGE_CANCEL;
    cancel.id = 7ULL;
    reusedLen = written;
    CHECK(envelope_encode(&cancel, encoded, &reusedLen) == ENVELOPE_TRUE);
    CHECK(encoded[4] == 5 && encoded[6] == 0);
    CHECK(envelope_decode(encoded, reusedLen, &output) == ENVELOPE_TRUE);
    CHECK(output.type == ENVELOPE_MESSAGE_CANCEL && output.id == cancel.id);

    // 非法组合应被拒绝
    uint8_t header[48] = {};
    uint8_t *badBuf = nullptr;
    uint32_t badLen = 0U;

    envelope_t bad = streamOpen;
    bad.id = 0ULL; // STREAM 必须带非 0 id
    CHECK(envelope_encode(&bad, badBuf, &badLen) == ENVELOPE_FALSE);
    CHECK(envelope_encode_header(&bad, header, sizeof(header)) == 0U);

    bad = eventFrame;
    bad.id = 0ULL; // EVENT 必须带非 0 id
    CHECK(envelope_encode(&bad, badBuf, &badLen) == ENVELOPE_FALSE);
    CHECK(envelope_encode_header(&bad, header, sizeof(header)) == 0U);

    bad = eventFrame;
    bad.ctrl = ENVELOPE_CTRL_OPEN | ENVELOPE_CTRL_END; // EVENT 不允许同时 OPEN 与 END
    CHECK(envelope_encode(&bad, badBuf, &badLen) == ENVELOPE_FALSE);
    CHECK(envelope_encode_header(&bad, header, sizeof(header)) == 0U);

    // RESPONSE + ENVELOPE_CTRL_ERROR 应允许编解码
    envelope_t errReply = {};
    errReply.version = envelope_proto_version();
    errReply.type = ENVELOPE_MESSAGE_RESPONSE;
    errReply.ctrl = ENVELOPE_CTRL_ERROR;
    errReply.id = input.id;
    errReply.seq = streamOpen.seq;
    errReply.flag = input.flag;
    errReply.payload = payload;
    errReply.payloadLen = sizeof(payload);
    reusedLen = written;
    CHECK(envelope_encode(&errReply, encoded, &reusedLen) == ENVELOPE_TRUE);
    CHECK(envelope_decode(encoded, reusedLen, &output) == ENVELOPE_TRUE);
    CHECK(output.type == ENVELOPE_MESSAGE_RESPONSE);
    CHECK(output.ctrl == ENVELOPE_CTRL_ERROR);
    CHECK(encoded[4] == 2 && encoded[6] == 0x04);
    CHECK(output.id == errReply.id);
    CHECK(output.seq == errReply.seq);
    CHECK(envelope_payload_ctrl(encoded, reusedLen) == ENVELOPE_CTRL_ERROR);

    // Sync 仅用于要求回复的请求、流和事件。编解码都校验，头长不变。
    const envelope_t requests[] = {input, streamOpen, eventFrame};
    for (auto frame : requests)
    {
        frame.ctrl |= ENVELOPE_CTRL_EXPECT_REPLY | ENVELOPE_CTRL_SYNC;
        CHECK(envelope_encode_header(&frame, header, sizeof(header)) == 48U);
        CHECK(envelope_encode(&frame, encoded, &reusedLen) == ENVELOPE_TRUE);
        CHECK(envelope_decode(encoded, reusedLen, &output) == ENVELOPE_TRUE);
        CHECK(output.ctrl == frame.ctrl);
        if (frame.type == ENVELOPE_MESSAGE_EVENT)
        {
            CHECK(encoded[4] == 4 && encoded[6] == 0x19); // Open | Sync | ExpectReply
        }
        encoded[6] &= ~ENVELOPE_CTRL_EXPECT_REPLY;
        CHECK(envelope_decode(encoded, reusedLen, &output) == ENVELOPE_FALSE);
        frame.ctrl &= ~ENVELOPE_CTRL_EXPECT_REPLY;
        CHECK(envelope_encode_header(&frame, header, sizeof(header)) == 0U);
    }
    bad = errReply;
    bad.ctrl = ENVELOPE_CTRL_EXPECT_REPLY | ENVELOPE_CTRL_SYNC;
    CHECK(envelope_encode_header(&bad, header, sizeof(header)) == 0U);
    bad.type = ENVELOPE_MESSAGE_CANCEL;
    CHECK(envelope_encode_header(&bad, header, sizeof(header)) == 0U);

    bad = input;
    bad.ctrl = ENVELOPE_CTRL_OPEN; // REQUEST 不允许 OPEN
    CHECK(envelope_encode(&bad, badBuf, &badLen) == ENVELOPE_FALSE);
    CHECK(envelope_encode_header(&bad, header, sizeof(header)) == 0U);

    bad = input;
    bad.ctrl = ENVELOPE_CTRL_ERROR; // REQUEST 不允许 ERROR
    CHECK(envelope_encode(&bad, badBuf, &badLen) == ENVELOPE_FALSE);
    CHECK(envelope_encode_header(&bad, header, sizeof(header)) == 0U);

    bad = streamOpen;
    bad.ctrl = ENVELOPE_CTRL_ERROR; // STREAM 不允许 ERROR
    CHECK(envelope_encode(&bad, badBuf, &badLen) == ENVELOPE_FALSE);
    CHECK(envelope_encode_header(&bad, header, sizeof(header)) == 0U);

    bad = eventFrame;
    bad.ctrl = ENVELOPE_CTRL_ERROR; // EVENT 不允许 ERROR
    CHECK(envelope_encode(&bad, badBuf, &badLen) == ENVELOPE_FALSE);
    CHECK(envelope_encode_header(&bad, header, sizeof(header)) == 0U);

    bad = cancel;
    bad.ctrl = ENVELOPE_CTRL_ERROR; // CANCEL 不允许 ERROR
    CHECK(envelope_encode(&bad, badBuf, &badLen) == ENVELOPE_FALSE);
    CHECK(envelope_encode_header(&bad, header, sizeof(header)) == 0U);

    bad = input;
    bad.ctrl = 0x0020U; // 未定义控制位
    CHECK(envelope_encode(&bad, badBuf, &badLen) == ENVELOPE_FALSE);
    CHECK(envelope_encode_header(&bad, header, sizeof(header)) == 0U);

    bad = streamOpen;
    bad.ctrl = ENVELOPE_CTRL_OPEN | ENVELOPE_CTRL_END; // OPEN 与 END 不可同时设置
    CHECK(envelope_encode(&bad, badBuf, &badLen) == ENVELOPE_FALSE);
    CHECK(envelope_encode_header(&bad, header, sizeof(header)) == 0U);

    bad = cancel;
    bad.id = 0ULL; // CANCEL 必须带非 0 id
    CHECK(envelope_encode(&bad, badBuf, &badLen) == ENVELOPE_FALSE);
    CHECK(envelope_encode_header(&bad, header, sizeof(header)) == 0U);

    // 不支持的版本号（包括 0）应被拒绝
    envelope_t badVersion = input;
    badVersion.version = 0U;
    CHECK(envelope_encode(&badVersion, badBuf, &badLen) == ENVELOPE_FALSE);
    CHECK(envelope_encode_header(&badVersion, header, sizeof(header)) == 0U);
    badVersion.version = 99U;
    CHECK(envelope_encode(&badVersion, badBuf, &badLen) == ENVELOPE_FALSE);
    CHECK(envelope_encode_header(&badVersion, header, sizeof(header)) == 0U);
    encoded[0] = 99U;
    CHECK(envelope_payload_version(encoded, reusedLen) == 99U);
    CHECK(envelope_payload_id(encoded, reusedLen) == 0ULL);
    CHECK(envelope_payload_seq(encoded, reusedLen) == 0ULL);
    CHECK(envelope_payload_causality_id(encoded, reusedLen) == 0ULL);
    CHECK(envelope_payload_flag(encoded, reusedLen) == 0U);
    CHECK(envelope_payload_len(encoded, reusedLen) == 0U);
    CHECK(envelope_decode(encoded, reusedLen, &output) == ENVELOPE_FALSE);

    delete[] encoded;
    return 0;
}
