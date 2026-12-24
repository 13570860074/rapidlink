#ifndef CLIENT_TASK_H
#define CLIENT_TASK_H

#ifndef RAPIDJSON_HAS_STDSTRING
#define RAPIDJSON_HAS_STDSTRING 1
#endif

#include "envelope.h"
#include "rapidjson/document.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/writer.h"
#include <cstdint>
#include <string>
#include <vector>

/**
 * 客户端内部控制任务基类：
 * 每个核心协议任务（宿主握手解析、客户端握手构造、查询宿主信息、共享内存通道创建/关闭）独立声明为一个派生类，
 * 载荷统一采用标准 UTF-8 JSON 对象，与宿主侧 task-manager/core 下的任务类镜像对称。
 */
class Task
{
public:
	static constexpr uint32_t kMaxHostDataBytes = 256U * 1024U;

	virtual ~Task() = default;

	virtual uint32_t flag() const = 0;

	/** 构造最小标准 JSON 空对象 "{}" 字节流 */
	static inline std::vector<uint8_t> encodeEmptyObject()
	{
		return {static_cast<uint8_t>('{'), static_cast<uint8_t>('}')};
	}

	/** 将 RapidJSON Document 序列化为紧凑 UTF-8 JSON 字节流 */
	static inline std::vector<uint8_t> stringifyJson(const rapidjson::Document &doc)
	{
		rapidjson::StringBuffer buffer;
		rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
		doc.Accept(writer);
		const char *str = buffer.GetString();
		const size_t size = buffer.GetSize();
		return std::vector<uint8_t>(
			reinterpret_cast<const uint8_t *>(str),
			reinterpret_cast<const uint8_t *>(str) + size);
	}

	/** 解析并校验 UTF-8 标准 JSON 对象载荷 */
	static inline bool parseJsonObject(
		const uint8_t *data,
		uint32_t len,
		rapidjson::Document &outDoc,
		bool allowEmpty = false)
	{
		if (len == 0U)
		{
			if (!allowEmpty)
			{
				return false;
			}
			outDoc.SetObject();
			return true;
		}
		if (data == nullptr)
		{
			return false;
		}
		outDoc.Parse(reinterpret_cast<const char *>(data), static_cast<size_t>(len));
		return !outDoc.HasParseError() && outDoc.IsObject();
	}

	/** 将标准 JSON 载荷打包为完整 32 字节对齐二进制 Envelope 帧 */
	static inline std::vector<uint8_t> encodeEnvelopePacket(
		uint32_t version,
		uint64_t id,
		uint16_t type,
		uint16_t ctrl,
		uint32_t taskFlag,
		const uint8_t *payload,
		uint32_t payloadLen)
	{
		envelope_t envelope = {};
		envelope.version = version;
		envelope.type = type;
		envelope.ctrl = ctrl;
		envelope.id = id;
		envelope.flag = taskFlag;
		envelope.payload = payload;
		envelope.payloadLen = payloadLen;

		uint8_t *encoded = nullptr;
		uint32_t encodedLen = 0U;
		if (envelope_encode(&envelope, encoded, &encodedLen) != ENVELOPE_TRUE || encoded == nullptr)
		{
			delete[] encoded;
			return {};
		}
		std::vector<uint8_t> packet(encoded, encoded + encodedLen);
		delete[] encoded;
		return packet;
	}
};

#endif
