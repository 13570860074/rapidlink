#ifndef CLIENT_INIT_HOST_TASK_H
#define CLIENT_INIT_HOST_TASK_H

#include "host-manager/host-manager.h"
#include "FHostRegistry.h"
#include "task-manager/task.h"
#include <string>

/**
 * 宿主初始化握手任务（0xFFFF0001）：
 * 解析宿主连入后主动下发的首帧标准 UTF-8 JSON 宿主信息。
 */
class InitHostTask : public Task
{
public:
	static constexpr uint32_t kFlag = 0xFFFF0001U;

	uint32_t flag() const override
	{
		return kFlag;
	}

	static inline bool decodePayload(
		const uint8_t *data,
		uint32_t len,
		uint32_t envelopeVersion,
		HostAppInfo &out)
	{
		rapidjson::Document doc;
		if (!parseJsonObject(data, len, doc, false) ||
			!doc.HasMember("hostPort") ||
			!doc["hostPort"].IsInt())
		{
			return false;
		}

		out = HostAppInfo{};
		out.envelopeProtoVersion = envelopeVersion;
		out.hostPort = doc["hostPort"].GetInt();
		if (doc.HasMember("processId") && doc["processId"].IsUint())
		{
			out.processId = doc["processId"].GetUint();
		}
		if (doc.HasMember("hostType") && doc["hostType"].IsString())
		{
			out.hostType.assign(doc["hostType"].GetString(), doc["hostType"].GetStringLength());
		}
		if (doc.HasMember("domain") && doc["domain"].IsString())
		{
			out.domain = rapidlink::normalizeDomain(
				std::string(doc["domain"].GetString(), doc["domain"].GetStringLength()));
		}
		else
		{
			out.domain = "default";
		}

		if (doc.HasMember("hostData") && doc["hostData"].IsString())
		{
			const std::string rawData(doc["hostData"].GetString(), doc["hostData"].GetStringLength());
			const bool isBase64 =
				doc.HasMember("hostDataEncoding") &&
				doc["hostDataEncoding"].IsString() &&
				std::string(doc["hostDataEncoding"].GetString(), doc["hostDataEncoding"].GetStringLength()) == "base64";
			if (isBase64)
			{
				if (!rapidlink::detail::base64Decode(rawData, out.hostData))
				{
					return false;
				}
			}
			else
			{
				out.hostData.assign(
					reinterpret_cast<const uint8_t *>(rawData.data()),
					reinterpret_cast<const uint8_t *>(rawData.data()) + rawData.size());
			}
			if (out.hostData.size() > kMaxHostDataBytes)
			{
				return false;
			}
		}
		return true;
	}

	static inline bool decodeEnvelope(const envelope_t &envelope, HostAppInfo &out)
	{
		if (envelope.flag != kFlag)
		{
			return false;
		}
		return decodePayload(envelope.payload, envelope.payloadLen, envelope.version, out);
	}
};

#endif
