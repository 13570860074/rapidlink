#ifndef CLIENT_CLOSE_FAST_CHANNEL_TASK_H
#define CLIENT_CLOSE_FAST_CHANNEL_TASK_H

#include "protocol/control.h"
#include "protocol/task.h"

/**
 * 关闭每连接独占 Fast Track 共享内存加速通道任务（0xFFFF0006）：
 * 发送标准 JSON 请求 "{}"。
 */
class CloseFastChannelTask
{
  public:
    static constexpr uint32_t kFlag = rapidlink::control::kCloseFastChannel;

    static inline std::vector<uint8_t> buildEnvelope(uint32_t envelopeVersion, uint64_t id)
    {
        const std::vector<uint8_t> payload = Task::encodeEmptyObject();
        return Task::encodeEnvelopePacket(envelopeVersion, id, ENVELOPE_MESSAGE_REQUEST, ENVELOPE_CTRL_NONE, kFlag,
                                          payload.data(), static_cast<uint32_t>(payload.size()));
    }
};

#endif
