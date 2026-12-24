#ifndef CLIENT_CLOSE_FAST_CHANNEL_TASK_H
#define CLIENT_CLOSE_FAST_CHANNEL_TASK_H

#include "task-manager/task.h"

/**
 * 关闭每连接独占 64MB Fast Track 共享内存加速通道任务（0xFFFF0006）：
 * 发送标准 JSON 请求 "{}"。
 */
class CloseFastChannelTask : public Task
{
public:
	static constexpr uint32_t kFlag = 0xFFFF0006U;

	uint32_t flag() const override
	{
		return kFlag;
	}

	static inline std::vector<uint8_t> buildEnvelope(uint32_t envelopeVersion, uint64_t id)
	{
		const std::vector<uint8_t> payload = encodeEmptyObject();
		return encodeEnvelopePacket(
			envelopeVersion,
			id,
			ENVELOPE_MESSAGE_REQUEST,
			ENVELOPE_CTRL_NONE,
			kFlag,
			payload.data(),
			static_cast<uint32_t>(payload.size()));
	}
};

#endif
