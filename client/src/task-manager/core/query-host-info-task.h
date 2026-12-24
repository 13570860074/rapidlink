#ifndef CLIENT_QUERY_HOST_INFO_TASK_H
#define CLIENT_QUERY_HOST_INFO_TASK_H

#include "task-manager/core/init-host-task.h"

/**
 * 查询宿主信息任务（0xFFFF0003）：
 * 发送标准 JSON 请求 "{}" 并解析宿主返回的标准 JSON 信息。
 */
class QueryHostInfoTask : public Task
{
public:
	static constexpr uint32_t kFlag = 0xFFFF0003U;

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
			ENVELOPE_CTRL_EXPECT_REPLY,
			kFlag,
			payload.data(),
			static_cast<uint32_t>(payload.size()));
	}

	static inline bool decodeReply(const envelope_t &envelope, HostAppInfo &out)
	{
		if (envelope.type != ENVELOPE_MESSAGE_RESPONSE)
		{
			return false;
		}
		return InitHostTask::decodePayload(envelope.payload, envelope.payloadLen, envelope.version, out);
	}
};

#endif
