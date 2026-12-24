#pragma once

/**
 * FBufferBuilder / FBufferReader —— 基于 byte 数组的定长字段序列化库（C++ 版）
 *
 * - FBufferBuilder：拥有可写 buffer，负责序列化。
 * - FBufferReader：引用外部数据，负责反序列化；不复制、不拥有 buffer。
 *
 * Wire 格式：
 *
 *   ┌──────────────────────────────────────────────────────────────┐
 *   │ version (uint32, 4 bytes)                                    │  偏移 0
 *   │ count (uint32, 4 bytes)                                      │  偏移 4
 *   ├────────────────┬────────────────┬────────────────────────────┤
 *   │ entry.field_id │ entry.offset   │ entry.length（各 4 bytes） │  偏移 8
 *   │ 后续 entry...  │                │                            │  每个 12 bytes
 *   ├────────────────┴────────────────┴────────────────────────────┤
 *   │ payload 数据                                                 │  偏移 8 + count*12
 *   └──────────────────────────────────────────────────────────────┘
 *
 *   - offset 是相对于 payload 区起始位置的字节偏移。
 *   - 所有数值以小端序（little-endian）存储。
 *   - Builder 分别保存 header 与 payload，调用 data() 时才合并。
 *
 * Builder 支持两种写法：
 *   - 无 field_id：使用递增的字段 id 追加。
 *   - 有 field_id：按字段 id 更新已有字段，或追加新字段。
 *
 * Reader 读取顺序模式：调用 reset() 重置游标后，无参数 readXxx() 按表头顺序读。
 */

#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <string>
#include <stdexcept>

class FBufferBuilder
{
private:
	uint8_t      *m_header;
	uint8_t      *m_payload;
	uint8_t      *m_data;
	uint32_t      m_headerCapacity;
	uint32_t      m_headerSize;
	uint32_t      m_payloadCapacity;
	uint32_t      m_payloadSize;
	uint32_t      m_dataCapacity;
	uint32_t      m_count;
	uint32_t      m_nextFieldId;
	uint32_t      m_version;

	static const uint32_t INIT_CAP = 512;

private:
	// --- 小端读写（独立于宿主字节序） ---
	static inline uint32_t readU32LE(const uint8_t *p)
	{
		return (uint32_t)p[0]
			| ((uint32_t)p[1] << 8)
			| ((uint32_t)p[2] << 16)
			| ((uint32_t)p[3] << 24);
	}
	static inline void writeU32LE(uint8_t *p, uint32_t v)
	{
		p[0] = (uint8_t)(v & 0xFF);
		p[1] = (uint8_t)((v >> 8) & 0xFF);
		p[2] = (uint8_t)((v >> 16) & 0xFF);
		p[3] = (uint8_t)((v >> 24) & 0xFF);
	}
	static inline void writeU16LE(uint8_t *p, uint16_t v)
	{
		p[0] = (uint8_t)(v & 0xFF);
		p[1] = (uint8_t)((v >> 8) & 0xFF);
	}
	static inline void writeU64LE(uint8_t *p, uint64_t v)
	{
		writeU32LE(p, (uint32_t)(v & 0xFFFFFFFFu));
		writeU32LE(p + 4, (uint32_t)((v >> 32) & 0xFFFFFFFFu));
	}

	void initEmpty()
	{
		this->m_header = NULL;
		this->m_payload = NULL;
		this->m_data = NULL;
		this->m_headerCapacity = 0;
		this->m_headerSize = 8;
		this->m_payloadCapacity = 0;
		this->m_payloadSize = 0;
		this->m_dataCapacity = 0;
		this->m_count = 0;
		this->m_nextFieldId = 0;
		ensureCapacity(this->m_header, this->m_headerCapacity, 0, this->m_headerSize);
		writeU32LE(this->m_header, this->m_version);
		writeU32LE(this->m_header + 4, 0);
	}

	/** 确保指定 buffer 容量 >= needed，并保留前 usedSize 字节。 */
	static void ensureCapacity(uint8_t *&buf, uint32_t &capacity, uint32_t usedSize, uint32_t needed)
	{
		if (needed <= capacity)
		{
			return;
		}
		uint32_t newCap = capacity == 0 ? INIT_CAP : capacity * 2;
		if (newCap < needed)
		{
			newCap = needed;
		}
		uint8_t *newBuf = new uint8_t[newCap];
		if (usedSize > 0)
		{
			std::memcpy(newBuf, buf, usedSize);
		}
		delete[] buf;
		buf = newBuf;
		capacity = newCap;
	}

	bool findEntry(uint32_t field_id, uint32_t &entryIndex) const
	{
		for (uint32_t i = 0; i < this->m_count; i++)
		{
			if (readU32LE(this->m_header + 8 + i * 12) == field_id)
			{
				entryIndex = i;
				return true;
			}
		}
		return false;
	}

	/** 新字段追加到表头末尾，其 payload 也从包体末尾开始。 */
	uint32_t appendEntry(uint32_t field_id)
	{
		ensureCapacity(this->m_header, this->m_headerCapacity, this->m_headerSize, this->m_headerSize + 12);
		uint32_t entryIndex = this->m_count;
		uint32_t entryPos = 8 + entryIndex * 12;
		writeU32LE(this->m_header + entryPos, field_id);
		writeU32LE(this->m_header + entryPos + 4, this->m_payloadSize);
		writeU32LE(this->m_header + entryPos + 8, 0);
		this->m_count++;
		this->m_headerSize += 12;
		writeU32LE(this->m_header + 4, this->m_count);
		if (field_id >= this->m_nextFieldId)
		{
			this->m_nextFieldId = field_id + 1;
		}
		return entryIndex;
	}

	/** 调整字段 payload 长度，并同步移动后续字段的 offset。 */
	void resizeEntry(uint32_t entryIndex, uint32_t newLength)
	{
		uint32_t entryPos = 8 + entryIndex * 12;
		uint32_t payloadOffset = readU32LE(this->m_header + entryPos + 4);
		uint32_t oldLength = readU32LE(this->m_header + entryPos + 8);
		if (newLength == oldLength)
		{
			return;
		}

		uint32_t afterOld = payloadOffset + oldLength;
		uint32_t afterNew = payloadOffset + newLength;
		if (newLength > oldLength)
		{
			uint32_t delta = newLength - oldLength;
			ensureCapacity(this->m_payload, this->m_payloadCapacity, this->m_payloadSize, this->m_payloadSize + delta);
			uint32_t tailLen = this->m_payloadSize - afterOld;
			if (tailLen > 0)
			{
				std::memmove(this->m_payload + afterNew, this->m_payload + afterOld, tailLen);
			}
			for (uint32_t i = entryIndex + 1; i < this->m_count; i++)
			{
				uint32_t pos = 8 + i * 12 + 4;
				writeU32LE(this->m_header + pos, readU32LE(this->m_header + pos) + delta);
			}
			this->m_payloadSize += delta;
		}
		else
		{
			uint32_t delta = oldLength - newLength;
			uint32_t tailLen = this->m_payloadSize - afterOld;
			if (tailLen > 0)
			{
				std::memmove(this->m_payload + afterNew, this->m_payload + afterOld, tailLen);
			}
			for (uint32_t i = entryIndex + 1; i < this->m_count; i++)
			{
				uint32_t pos = 8 + i * 12 + 4;
				writeU32LE(this->m_header + pos, readU32LE(this->m_header + pos) - delta);
			}
			this->m_payloadSize -= delta;
		}
		writeU32LE(this->m_header + entryPos + 8, newLength);
	}

	/** 按 field_id 查找或创建字段，调整长度后返回 payload 可写地址。 */
	uint8_t *writeEntryPtr(uint32_t field_id, uint32_t newLength)
	{
		uint32_t entryIndex = 0;
		if (!this->findEntry(field_id, entryIndex))
		{
			entryIndex = this->appendEntry(field_id);
		}
		this->resizeEntry(entryIndex, newLength);
		if (this->m_payload == NULL)
		{
			ensureCapacity(this->m_payload, this->m_payloadCapacity, 0, 1);
		}
		uint32_t payloadOffset = readU32LE(this->m_header + 8 + entryIndex * 12 + 4);
		return this->m_payload + payloadOffset;
	}

public:
	FBufferBuilder(uint32_t version = 1) : m_version(version)
	{
		this->initEmpty();
	}

	FBufferBuilder(const FBufferBuilder &other)
	{
		this->m_header = NULL;
		this->m_payload = NULL;
		this->m_data = NULL;
		this->copyFrom(other);
	}

	FBufferBuilder &operator=(const FBufferBuilder &other)
	{
		if (this != &other)
		{
			this->copyFrom(other);
		}
		return *this;
	}

	~FBufferBuilder()
	{
		delete[] this->m_header;
		delete[] this->m_payload;
		delete[] this->m_data;
	}

private:
	void copyFrom(const FBufferBuilder &other)
	{
		delete[] this->m_header;
		delete[] this->m_payload;
		delete[] this->m_data;
		this->m_header = NULL;
		this->m_payload = NULL;
		this->m_data = NULL;
		this->m_headerCapacity = 0;
		this->m_payloadCapacity = 0;
		this->m_dataCapacity = 0;
		this->m_headerSize = other.m_headerSize;
		this->m_payloadSize = other.m_payloadSize;
		this->m_count = other.m_count;
		this->m_nextFieldId = other.m_nextFieldId;
		this->m_version = other.m_version;
		ensureCapacity(this->m_header, this->m_headerCapacity, 0, this->m_headerSize);
		std::memcpy(this->m_header, other.m_header, this->m_headerSize);
		if (this->m_payloadSize > 0)
		{
			ensureCapacity(this->m_payload, this->m_payloadCapacity, 0, this->m_payloadSize);
			std::memcpy(this->m_payload, other.m_payload, this->m_payloadSize);
		}
	}

public:
	/** 合并 header 与 payload；返回指针在下一次 data() 或 Builder 销毁前有效。 */
	const uint8_t *data()
	{
		ensureCapacity(this->m_data, this->m_dataCapacity, 0, this->size());
		std::memcpy(this->m_data, this->m_header, this->m_headerSize);
		if (this->m_payloadSize > 0)
		{
			std::memcpy(this->m_data + this->m_headerSize, this->m_payload, this->m_payloadSize);
		}
		return this->m_data;
	}

	/** 合并后的总字节数。 */
	uint32_t size() const { return this->m_headerSize + this->m_payloadSize; }

	/** 条目数 */
	uint32_t count() const { return this->m_count; }

	/** 协议版本号 */
	uint32_t version() const { return this->m_version; }

	// ===========================
	// 写操作（无 field_id 时追加）
	// ===========================

	void writeBoolean(bool val) { this->writeBoolean(this->m_nextFieldId, val); }
	void writeBoolean(uint32_t field_id, bool val)
	{
		uint8_t *p = this->writeEntryPtr(field_id, 1);
		p[0] = val ? 1 : 0;
	}

	void writeInt8(int8_t val) { this->writeInt8(this->m_nextFieldId, val); }
	void writeInt8(uint32_t field_id, int8_t val)
	{
		uint8_t *p = this->writeEntryPtr(field_id, 1);
		p[0] = (uint8_t)val;
	}

	void writeUint8(uint8_t val) { this->writeUint8(this->m_nextFieldId, val); }
	void writeUint8(uint32_t field_id, uint8_t val)
	{
		uint8_t *p = this->writeEntryPtr(field_id, 1);
		p[0] = val;
	}

	void writeInt16(int16_t val) { this->writeInt16(this->m_nextFieldId, val); }
	void writeInt16(uint32_t field_id, int16_t val)
	{
		uint8_t *p = this->writeEntryPtr(field_id, 2);
		writeU16LE(p, (uint16_t)val);
	}

	void writeUint16(uint16_t val) { this->writeUint16(this->m_nextFieldId, val); }
	void writeUint16(uint32_t field_id, uint16_t val)
	{
		uint8_t *p = this->writeEntryPtr(field_id, 2);
		writeU16LE(p, val);
	}

	void writeInt32(int32_t val) { this->writeInt32(this->m_nextFieldId, val); }
	void writeInt32(uint32_t field_id, int32_t val)
	{
		uint8_t *p = this->writeEntryPtr(field_id, 4);
		writeU32LE(p, (uint32_t)val);
	}

	void writeUint32(uint32_t val) { this->writeUint32(this->m_nextFieldId, val); }
	void writeUint32(uint32_t field_id, uint32_t val)
	{
		uint8_t *p = this->writeEntryPtr(field_id, 4);
		writeU32LE(p, val);
	}

	void writeFloat32(float val) { this->writeFloat32(this->m_nextFieldId, val); }
	void writeFloat32(uint32_t field_id, float val)
	{
		uint8_t *p = this->writeEntryPtr(field_id, 4);
		uint32_t u;
		std::memcpy(&u, &val, 4);
		writeU32LE(p, u);
	}

	void writeFloat64(double val) { this->writeFloat64(this->m_nextFieldId, val); }
	void writeFloat64(uint32_t field_id, double val)
	{
		uint8_t *p = this->writeEntryPtr(field_id, 8);
		uint64_t u;
		std::memcpy(&u, &val, 8);
		writeU64LE(p, u);
	}

	void writeString(const std::string &str) { this->writeString(this->m_nextFieldId, str); }
	void writeString(uint32_t field_id, const std::string &str)
	{
		uint32_t len = (uint32_t)str.size();
		uint8_t *p = this->writeEntryPtr(field_id, len);
		if (len > 0)
		{
			std::memcpy(p, str.data(), len);
		}
	}

	void writeString(const char *str) { this->writeString(this->m_nextFieldId, str); }
	void writeString(uint32_t field_id, const char *str)
	{
		uint32_t len = (str == NULL) ? 0 : (uint32_t)std::strlen(str);
		uint8_t *p = this->writeEntryPtr(field_id, len);
		if (len > 0)
		{
			std::memcpy(p, str, len);
		}
	}

	void writeBytes(const uint8_t *bytes, uint32_t len) { this->writeBytes(this->m_nextFieldId, bytes, len); }
	void writeBytes(uint32_t field_id, const uint8_t *bytes, uint32_t len)
	{
		uint8_t *p = this->writeEntryPtr(field_id, len);
		if (len > 0 && bytes != NULL)
		{
			std::memcpy(p, bytes, len);
		}
	}
};

/** 只读视图；传入的数据必须在 Reader 使用期间保持有效。 */
class FBufferReader
{
private:
	const uint8_t *m_header;
	const uint8_t *m_payload;
	uint32_t       m_payloadSize;
	uint32_t       m_count;
	uint32_t       m_cursor;
	uint32_t       m_version;

	static inline uint32_t readU32LE(const uint8_t *p)
	{
		return (uint32_t)p[0]
			| ((uint32_t)p[1] << 8)
			| ((uint32_t)p[2] << 16)
			| ((uint32_t)p[3] << 24);
	}
	static inline uint16_t readU16LE(const uint8_t *p)
	{
		return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
	}
	static inline uint64_t readU64LE(const uint8_t *p)
	{
		return (uint64_t)readU32LE(p)
			| ((uint64_t)readU32LE(p + 4) << 32);
	}

	/** 按 entry 位置读取 payload，并校验数据范围。 */
	const uint8_t *entryRangeAt(uint32_t entryIndex, uint32_t &outLength) const
	{
		if (entryIndex >= this->m_count)
		{
			throw std::out_of_range("FBufferReader entry out of range");
		}
		uint32_t entryPos = 8 + entryIndex * 12;
		uint32_t payloadOffset = readU32LE(this->m_header + entryPos + 4);
		outLength = readU32LE(this->m_header + entryPos + 8);
		if (payloadOffset > this->m_payloadSize || outLength > this->m_payloadSize - payloadOffset)
		{
			throw std::runtime_error("FBufferReader payload out of range");
		}
		return this->m_payload + payloadOffset;
	}

	/** 按 field_id 查找字段，而不是把 field_id 当作 entry 下标。 */
	const uint8_t *entryRange(uint32_t field_id, uint32_t &outLength) const
	{
		for (uint32_t i = 0; i < this->m_count; i++)
		{
			if (readU32LE(this->m_header + 8 + i * 12) == field_id)
			{
				return this->entryRangeAt(i, outLength);
			}
		}
		throw std::out_of_range("FBufferReader field_id not found");
	}

	const uint8_t *entryPtr(uint32_t field_id, uint32_t expectedLength) const
	{
		uint32_t length = 0;
		const uint8_t *p = this->entryRange(field_id, length);
		if (length != expectedLength)
		{
			throw std::runtime_error("FBufferReader entry length mismatch");
		}
		return p;
	}

	uint32_t fieldIdAt(uint32_t entryIndex) const
	{
		if (entryIndex >= this->m_count)
		{
			throw std::out_of_range("FBufferReader entry out of range");
		}
		return readU32LE(this->m_header + 8 + entryIndex * 12);
	}

public:
	FBufferReader(const uint8_t *data, uint32_t len)
		: m_header(data), m_payload(NULL), m_payloadSize(0), m_count(0), m_cursor(0), m_version(0)
	{
		if (data == NULL || len < 8)
		{
			throw std::invalid_argument("FBufferReader invalid buffer");
		}
		this->m_version = readU32LE(data);
		this->m_count = readU32LE(data + 4);
		if (this->m_count > (len - 8) / 12)
		{
			throw std::runtime_error("FBufferReader invalid field table");
		}
		uint32_t headerSize = 8 + this->m_count * 12;
		this->m_payload = data + headerSize;
		this->m_payloadSize = len - headerSize;
	}

	/** 协议版本号 */
	uint32_t version() const { return this->m_version; }

	/** 条目数 */
	uint32_t count() const { return this->m_count; }

	/** 重置顺序读游标 */
	void reset() { this->m_cursor = 0; }

	// ===========================
	// 读操作（无 field_id 时按表头顺序读）
	// ===========================

	bool readBoolean() { return this->readBoolean(this->fieldIdAt(this->m_cursor++)); }
	bool readBoolean(uint32_t field_id) const
	{
		const uint8_t *p = this->entryPtr(field_id, 1);
		return p[0] != 0;
	}

	int8_t readInt8() { return this->readInt8(this->fieldIdAt(this->m_cursor++)); }
	int8_t readInt8(uint32_t field_id) const
	{
		const uint8_t *p = this->entryPtr(field_id, 1);
		return (int8_t)p[0];
	}

	uint8_t readUint8() { return this->readUint8(this->fieldIdAt(this->m_cursor++)); }
	uint8_t readUint8(uint32_t field_id) const
	{
		const uint8_t *p = this->entryPtr(field_id, 1);
		return p[0];
	}

	int16_t readInt16() { return this->readInt16(this->fieldIdAt(this->m_cursor++)); }
	int16_t readInt16(uint32_t field_id) const
	{
		const uint8_t *p = this->entryPtr(field_id, 2);
		return (int16_t)readU16LE(p);
	}

	uint16_t readUint16() { return this->readUint16(this->fieldIdAt(this->m_cursor++)); }
	uint16_t readUint16(uint32_t field_id) const
	{
		const uint8_t *p = this->entryPtr(field_id, 2);
		return readU16LE(p);
	}

	int32_t readInt32() { return this->readInt32(this->fieldIdAt(this->m_cursor++)); }
	int32_t readInt32(uint32_t field_id) const
	{
		const uint8_t *p = this->entryPtr(field_id, 4);
		return (int32_t)readU32LE(p);
	}

	uint32_t readUint32() { return this->readUint32(this->fieldIdAt(this->m_cursor++)); }
	uint32_t readUint32(uint32_t field_id) const
	{
		const uint8_t *p = this->entryPtr(field_id, 4);
		return readU32LE(p);
	}

	float readFloat32() { return this->readFloat32(this->fieldIdAt(this->m_cursor++)); }
	float readFloat32(uint32_t field_id) const
	{
		const uint8_t *p = this->entryPtr(field_id, 4);
		uint32_t u = readU32LE(p);
		float v;
		std::memcpy(&v, &u, 4);
		return v;
	}

	double readFloat64() { return this->readFloat64(this->fieldIdAt(this->m_cursor++)); }
	double readFloat64(uint32_t field_id) const
	{
		const uint8_t *p = this->entryPtr(field_id, 8);
		uint64_t u = readU64LE(p);
		double v;
		std::memcpy(&v, &u, 8);
		return v;
	}

	std::string readString() { return this->readString(this->fieldIdAt(this->m_cursor++)); }
	std::string readString(uint32_t field_id) const
	{
		uint32_t len = 0;
		const uint8_t *p = this->entryRange(field_id, len);
		return std::string((const char *)p, (size_t)len);
	}

	/** 返回 payload 数据指针并通过出参告知长度（指针指向传入的 buffer）。 */
	const uint8_t *readBytes(uint32_t &outLength) { return this->readBytes(this->fieldIdAt(this->m_cursor++), outLength); }
	const uint8_t *readBytes(uint32_t field_id, uint32_t &outLength) const
	{
		return this->entryRange(field_id, outLength);
	}
};
