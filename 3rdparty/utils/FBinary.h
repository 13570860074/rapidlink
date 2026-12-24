#pragma once

#include <cstring>
#include <fstream>
#include <string>
#include <utility>

class FBinary
{
private:
	unsigned int m_pos;
	unsigned int m_len;
	unsigned int m_size;
	char* m_buff;

private:
	inline void clearBuffer()
	{
		if (this->m_buff != NULL)
		{
			delete[] this->m_buff;
			this->m_buff = NULL;
		}
		this->m_pos = 0;
		this->m_len = 0;
		this->m_size = 0;
	}

	inline void assignFrom(const FBinary& _data)
	{
		this->m_pos = _data.m_pos;
		this->m_len = _data.m_len;
		this->m_size = _data.m_size;

		if (_data.m_size == 0 || _data.m_buff == NULL)
		{
			this->m_buff = NULL;
			return;
		}

		this->m_buff = new char[this->m_size];
		std::memcpy(this->m_buff, _data.m_buff, this->m_size);
	}

	inline void ensureCapacity(unsigned int _appendLen)
	{
		if (this->m_size == 0)
		{
			this->m_pos = 0;
			this->m_len = 0;
			this->m_size = 512;
			this->m_buff = new char[this->m_size];
		}

		while (this->m_pos + _appendLen > this->m_size)
		{
			char* temp = new char[this->m_size * 2];
			std::memset(temp, 0, this->m_size * 2);
			std::memcpy(temp, this->m_buff, this->m_size);

			delete[] this->m_buff;
			this->m_buff = temp;
			this->m_size *= 2;
		}
	}

	inline bool canRead(unsigned int _readLen) const
	{
		return this->m_buff != NULL && this->m_pos + _readLen <= this->m_len;
	}

	template <typename TValue>
	inline void writePod(const TValue& _val)
	{
		this->ensureCapacity((unsigned int)sizeof(TValue));
		std::memcpy(this->m_buff + this->m_pos, &_val, sizeof(TValue));
		this->m_pos += (unsigned int)sizeof(TValue);
		this->m_len = this->m_pos;
	}

	template <typename TValue>
	inline bool readPod(TValue& _val)
	{
		if (!this->canRead((unsigned int)sizeof(TValue)))
		{
			return false;
		}

		std::memcpy(&_val, this->m_buff + this->m_pos, sizeof(TValue));
		this->m_pos += (unsigned int)sizeof(TValue);
		return true;
	}

	template <typename TValue>
	static inline TValue readPodAt(const char* _data, unsigned int _pos)
	{
		TValue val;
		std::memcpy(&val, _data + _pos, sizeof(TValue));
		return val;
	}

public:
	inline FBinary()
	{
		this->m_pos = 0;
		this->m_len = 0;
		this->m_size = 0;
		this->m_buff = NULL;
	}

	inline FBinary(const FBinary& _data)
	{
		this->m_pos = 0;
		this->m_len = 0;
		this->m_size = 0;
		this->m_buff = NULL;
		this->assignFrom(_data);
	}

	inline ~FBinary()
	{
		this->clearBuffer();
	}

	inline FBinary& operator=(const FBinary& _data)
	{
		if (this != &_data)
		{
			this->clearBuffer();
			this->assignFrom(_data);
		}
		return *this;
	}

	inline void allocateMemory()
	{
		this->ensureCapacity(this->m_size == 0 ? 1U : this->m_size + 1U);
	}

	/** 获得buff数据 */
	inline const char* data()
	{
		return this->m_buff;
	}

	inline const char data(unsigned int _pos)
	{
		return this->m_buff[_pos];
	}

	inline const char* data(unsigned int _pos, unsigned int _len)
	{
		char* val = new char[_len];
		for (unsigned int i = 0; i < _len; i++)
		{
			val[i] = this->m_buff[i + _pos];
		}
		return val;
	}

	/** 载入buff */
	inline void load(const char* _data, unsigned int _len)
	{
		this->clearBuffer();

		if (_data == NULL || _len == 0)
		{
			return;
		}

		this->m_buff = new char[_len];
		std::memcpy(this->m_buff, _data, _len);

		this->m_pos = 0;
		this->m_len = _len;
		this->m_size = _len;
	}

	inline int locator(const char* _data, unsigned int _len)
	{
		int val = -1;

		if (_data == NULL || _len == 0 || this->m_buff == NULL)
		{
			return val;
		}

		for (unsigned int i = this->m_pos; i < this->m_len; i++)
		{
			if (i + _len > this->m_len)
			{
				break;
			}

			bool matched = true;
			for (unsigned int u = 0; u < _len; u++)
			{
				if (_data[u] != this->m_buff[i + u])
				{
					matched = false;
					break;
				}
			}

			if (matched)
			{
				val = (int)i;
				break;
			}
		}

		return val;
	}

	/** 保存文件 */
	inline void saveAs(const std::string& _fileName)
	{
		std::ofstream outFile(_fileName.c_str(), std::ios::out | std::ios::binary);
		if (!outFile.is_open())
		{
			return;
		}

		if (this->m_buff != NULL && this->m_len > 0)
		{
			outFile.write(this->m_buff, this->len());
		}
		outFile.close();
	}

	/** 加载文件 */
	inline void loadFile(const char _fileName[])
	{
		this->clearBuffer();

		std::ifstream file(_fileName, std::ios::in | std::ios::binary);
		if (!file.is_open())
		{
			return;
		}

		file.seekg(0, std::ios::end);
		std::streamoff fileSize = file.tellg();
		file.seekg(0, std::ios::beg);

		if (fileSize <= 0)
		{
			file.close();
			return;
		}

		this->m_size = (unsigned int)fileSize;
		this->m_len = (unsigned int)fileSize;
		this->m_pos = 0;
		this->m_buff = new char[this->m_size];

		file.read(this->m_buff, this->m_size);
		file.close();
	}

	/** 获得位置 */
	inline unsigned int position()
	{
		return this->m_pos;
	}

	/** 设置位置 */
	inline void setPosition(unsigned int _pos)
	{
		this->m_pos = _pos;
	}

	/** 获得数据长度 */
	inline unsigned int len()
	{
		return this->m_len;
	}

	/** 写入布尔数据 */
	inline void writeBoolean(const bool& _val)
	{
		this->writePod(_val);
	}

	inline void writeInt8(const char& _val)
	{
		this->writePod(_val);
	}

	inline void writeUint8(const unsigned char& _val)
	{
		this->writePod(_val);
	}

	inline void writeInt16(const short& _val)
	{
		this->writePod(_val);
	}

	inline void writeUint16(const unsigned short& _val)
	{
		this->writePod(_val);
	}

	inline void writeInt32(const int& _val)
	{
		this->writePod(_val);
	}

	inline void writeUint32(const unsigned int& _val)
	{
		this->writePod(_val);
	}

	inline void writeInt64(const long long& _val)
	{
		this->writePod(_val);
	}

	inline void writeUint64(const unsigned long long& _val)
	{
		this->writePod(_val);
	}

	inline void writeFloat32(float _val)
	{
		this->writePod(_val);
	}

	inline void writeFloat64(double _val)
	{
		this->writePod(_val);
	}


	inline void writeString(const char* _val, unsigned int _len)
	{
		this->writeUint32(_len);
		if (_len == 0)
		{
			return;
		}

		this->ensureCapacity(_len);
		for (unsigned int i = 0; i < _len; i++)
		{
			this->m_buff[this->m_pos++] = _val[i];
		}

		this->m_len = this->m_pos;
	}

	inline void writeAddress(const void* p)
	{
		this->writePod(p);
	}

	inline void writeBinary(char* _data, unsigned int _len)
	{
		this->writeUint32(_len);
		if (_len == 0)
		{
			return;
		}

		this->ensureCapacity(_len);
		for (unsigned int i = 0; i < _len; i++)
		{
			this->m_buff[this->m_pos++] = _data[i];
		}
		this->m_len = this->m_pos;
	}

	inline void writeData(char* _data, unsigned int _len)
	{
		if (_len == 0)
		{
			return;
		}

		this->ensureCapacity(_len);
		for (unsigned int i = 0; i < _len; i++)
		{
			this->m_buff[this->m_pos++] = _data[i];
		}
		this->m_len = this->m_pos;
	}

	inline bool readBoolean(bool& val)
	{
		return this->readPod(val);
	}

	inline bool readInt8(char& val)
	{
		return this->readPod(val);
	}

	inline bool readUint8(unsigned char& val)
	{
		return this->readPod(val);
	}

	inline bool readInt16(short& val)
	{
		return this->readPod(val);
	}

	inline bool readUint16(unsigned short& val)
	{
		return this->readPod(val);
	}

	inline bool readInt32(int& val)
	{
		return this->readPod(val);
	}

	inline bool readUint32(unsigned int& val)
	{
		return this->readPod(val);
	}

	inline bool readInt64(long long& val)
	{
		return this->readPod(val);
	}

	inline bool readUint64(unsigned long long& val)
	{
		return this->readPod(val);
	}

	inline bool readFloat32(float& val)
	{
		return this->readPod(val);
	}

	inline bool readFloat64(double& val)
	{
		return this->readPod(val);
	}

	inline bool readString(char*& _val, unsigned int& _len)
	{
		if (!this->readUint32(_len))
		{
			return false;
		}

		if (!this->canRead(_len))
		{
			_len = 0;
			return false;
		}

		_val = new char[_len + 1];
		for (unsigned int i = 0; i < _len; i++)
		{
			_val[i] = (char)this->m_buff[this->m_pos++];
		}
		_val[_len] = 0;
		return true;
	}

	inline bool readAddress(void*& val)
	{
		const void* temp = NULL;
		if (!this->readPod(temp))
		{
			return false;
		}

		val = const_cast<void*>(temp);
		return true;
	}

	inline bool readBinary(char*& _data, unsigned int& _len)
	{
		if (!this->readUint32(_len))
		{
			return false;
		}

		if (!this->canRead(_len))
		{
			_len = 0;
			return false;
		}

		_data = new char[_len];
		for (unsigned int i = 0; i < _len; i++)
		{
			_data[i] = this->m_buff[this->m_pos++];
		}
		return true;
	}

	inline bool readData(char*& _data, unsigned int _len)
	{
		if (!this->canRead(_len))
		{
			return false;
		}

		for (unsigned int i = 0; i < _len; i++)
		{
			_data[i] = this->m_buff[this->m_pos++];
		}
		return true;
	}

	inline static bool readBoolean(const char* _data, unsigned int _pos)
	{
		return readPodAt<bool>(_data, _pos);
	}

	inline static char readInt8(const char* _data, unsigned int _pos)
	{
		return readPodAt<char>(_data, _pos);
	}

	inline static unsigned char readUint8(const char* _data, unsigned int _pos)
	{
		return readPodAt<unsigned char>(_data, _pos);
	}

	inline static short readInt16(const char* _data, unsigned int _pos)
	{
		return readPodAt<short>(_data, _pos);
	}

	inline static unsigned short readUint16(const char* _data, unsigned int _pos)
	{
		return readPodAt<unsigned short>(_data, _pos);
	}

	inline static int readInt32(const char* _data, unsigned int _pos)
	{
		return readPodAt<int>(_data, _pos);
	}

	inline static unsigned int readUint32(const char* _data, unsigned int _pos)
	{
		return readPodAt<unsigned int>(_data, _pos);
	}

	inline static long long readInt64(const char* _data, unsigned int _pos)
	{
		return readPodAt<long long>(_data, _pos);
	}

	inline static unsigned long long readUint64(const char* _data, unsigned int _pos)
	{
		return readPodAt<unsigned long long>(_data, _pos);
	}

	inline static float readFloat32(const char* _data, unsigned int _pos)
	{
		return readPodAt<float>(_data, _pos);
	}

	inline static double readFloat64(const char* _data, unsigned int _pos)
	{
		return readPodAt<double>(_data, _pos);
	}

	inline static std::string readString(const char* _data, unsigned int _pos)
	{
		unsigned int len = readPodAt<unsigned int>(_data, _pos);
		char* temp = new char[len + 1];

		for (unsigned int i = 0; i < len; i++)
		{
			temp[i] = _data[_pos + 4 + i];
		}
		temp[len] = '\0';

		std::string str = temp;
		delete[] temp;
		return str;
	}

	inline static void* readAddress(const char* _data, unsigned int _pos)
	{
		const void* val = readPodAt<const void*>(_data, _pos);
		return const_cast<void*>(val);
	}
};
