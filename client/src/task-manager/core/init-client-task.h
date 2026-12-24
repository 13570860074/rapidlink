#ifndef CLIENT_INIT_CLIENT_TASK_H
#define CLIENT_INIT_CLIENT_TASK_H

#include "task-manager/task.h"

/**
 * 客户端初始化握手任务（0xFFFF0002）：
 * 连接建立后向宿主发送首帧标准 UTF-8 JSON 客户端握手信封（id == 0）。
 */
class InitClientTask : public Task
{
public:
	static constexpr uint32_t kFlag = 0xFFFF0002U;

	uint32_t flag() const override
	{
		return kFlag;
	}

	static inline std::vector<uint8_t> encodePayload()
	{
		rapidjson::Document doc;
		doc.SetObject();
		rapidjson::Document::AllocatorType &alloc = doc.GetAllocator();
		doc.AddMember("protocol", std::string("rapidlink"), alloc);
		doc.AddMember("version", 1U, alloc);
		return stringifyJson(doc);
	}

	static inline std::vector<uint8_t> buildEnvelope(uint32_t envelopeVersion)
	{
		const std::vector<uint8_t> payload = encodePayload();
		return encodeEnvelopePacket(
			envelopeVersion,
			0ULL,
			ENVELOPE_MESSAGE_REQUEST,
			ENVELOPE_CTRL_NONE,
			kFlag,
			payload.data(),
			static_cast<uint32_t>(payload.size()));
	}
};

#endif
