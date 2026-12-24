#ifndef CLIENT_CREATE_FAST_CHANNEL_TASK_H
#define CLIENT_CREATE_FAST_CHANNEL_TASK_H

#include "task-manager/task.h"
#include <string>

/**
 * 创建每连接独占 64MB Fast Track 共享内存加速通道任务（0xFFFF0005）：
 * 发送标准 JSON 请求 "{}" 并解析宿主返回的标准 JSON {"stateCode":0,"channelName":"..."}。
 */
class CreateFastChannelTask : public Task
{
public:
	static constexpr uint32_t kFlag = 0xFFFF0005U;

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

	static inline bool decodeReply(const envelope_t &envelope, std::string &outChannelName)
	{
		outChannelName.clear();
		if (envelope.type != ENVELOPE_MESSAGE_RESPONSE)
		{
			return false;
		}
		rapidjson::Document doc;
		if (!parseJsonObject(envelope.payload, envelope.payloadLen, doc, false) ||
			!doc.HasMember("stateCode") ||
			!doc["stateCode"].IsInt() ||
			doc["stateCode"].GetInt() != 0 ||
			!doc.HasMember("channelName") ||
			!doc["channelName"].IsString())
		{
			return false;
		}
		outChannelName.assign(doc["channelName"].GetString(), doc["channelName"].GetStringLength());
		return !outChannelName.empty();
	}
};

#endif
