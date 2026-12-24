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

int main()
{
    const uint8_t payload[] = {0xaa, 0xbb, 0xcc};
    envelope_t input = {};
    input.version = envelope_proto_version();
    input.type = ENVELOPE_MESSAGE_REQUEST;
    input.ctrl = ENVELOPE_CTRL_EXPECT_REPLY;
    input.id = UINT64_C(0x00123456789abcde);
    input.seq = 0ULL;
    input.flag = 0x12345678U;
    input.payload = payload;
    input.payloadLen = sizeof(payload);

    uint8_t *encoded = nullptr;
    uint32_t written = 0U;
    CHECK(envelope_encode(&input, encoded, &written) == ENVELOPE_TRUE);
    const uint32_t headerSize = envelope_header_size(input.version);
    CHECK(headerSize == 32U);
    CHECK(envelope_header_size(0U) == 32U);
    CHECK(envelope_header_size(99U) == 0U);
    CHECK(written == headerSize + sizeof(payload));
    CHECK(envelope_payload_version(encoded, written) == input.version);
    CHECK(envelope_payload_type(encoded, written) == input.type);
    CHECK(envelope_payload_ctrl(encoded, written) == input.ctrl);
    CHECK(envelope_payload_id(encoded, written) == input.id);
    CHECK(envelope_payload_seq(encoded, written) == input.seq);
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
    CHECK(envelope_decode(encoded, reusedLen, &output) == ENVELOPE_TRUE);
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

    // 非法组合应被拒绝
    uint8_t header[32] = {};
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

    bad = input;
    bad.ctrl = ENVELOPE_CTRL_OPEN; // REQUEST 不允许 OPEN
    CHECK(envelope_encode(&bad, badBuf, &badLen) == ENVELOPE_FALSE);
    CHECK(envelope_encode_header(&bad, header, sizeof(header)) == 0U);

    bad = input;
    bad.ctrl = 0x0008U; // 未定义控制位（原 EVENT 位已移除）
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
    CHECK(envelope_payload_flag(encoded, reusedLen) == 0U);
    CHECK(envelope_payload_len(encoded, reusedLen) == 0U);
    CHECK(envelope_decode(encoded, reusedLen, &output) == ENVELOPE_FALSE);

    delete[] encoded;
    return 0;
}
