#ifndef FENCODING_H
#define FENCODING_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

/** UTF-8 文本校验与 Base64 编解码工具。 */
class FEncoding
{
public:
	FEncoding() = delete;

	/** 判断字节序列是否适合直接作为 UTF-8 文本传输。 */
	static bool isValidPrintableUtf8(const std::vector<uint8_t> &bytes)
	{
		std::size_t i = 0U;
		while (i < bytes.size())
		{
			const uint8_t c = bytes[i];
			if (c == 0U)
			{
				return false;
			}
			if (c < 0x80U)
			{
				if (c < 0x20U && c != '\t' && c != '\n' && c != '\r')
				{
					return false;
				}
				++i;
			}
			else if ((c & 0xE0U) == 0xC0U)
			{
				if (i + 1U >= bytes.size() || (bytes[i + 1U] & 0xC0U) != 0x80U || c < 0xC2U)
				{
					return false;
				}
				i += 2U;
			}
			else if ((c & 0xF0U) == 0xE0U)
			{
				/** 排除过长编码和 UTF-16 代理码点，非文本字节交给 Base64。 */
				if (i + 2U >= bytes.size() ||
					(c == 0xE0U && bytes[i + 1U] < 0xA0U) ||
					(c == 0xEDU && bytes[i + 1U] >= 0xA0U) ||
					(bytes[i + 1U] & 0xC0U) != 0x80U ||
					(bytes[i + 2U] & 0xC0U) != 0x80U)
				{
					return false;
				}
				i += 3U;
			}
			else if ((c & 0xF8U) == 0xF0U)
			{
				/** 四字节编码只允许 U+10000 至 U+10FFFF。 */
				if (i + 3U >= bytes.size() || c > 0xF4U ||
					(c == 0xF0U && bytes[i + 1U] < 0x90U) ||
					(c == 0xF4U && bytes[i + 1U] >= 0x90U) ||
					(bytes[i + 1U] & 0xC0U) != 0x80U ||
					(bytes[i + 2U] & 0xC0U) != 0x80U ||
					(bytes[i + 3U] & 0xC0U) != 0x80U)
				{
					return false;
				}
				i += 4U;
			}
			else
			{
				return false;
			}
		}
		return true;
	}

	/** 将字节序列编码为 Base64 字符串。 */
	static std::string base64Encode(const uint8_t *data, std::size_t len)
	{
		static const char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
		std::string out;
		out.reserve(((len + 2U) / 3U) * 4U);
		for (std::size_t i = 0U; i < len; i += 3U)
		{
			const uint32_t b0 = data[i];
			const uint32_t b1 = (i + 1U < len) ? data[i + 1U] : 0U;
			const uint32_t b2 = (i + 2U < len) ? data[i + 2U] : 0U;
			const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
			out.push_back(kTable[(triple >> 18) & 0x3FU]);
			out.push_back(kTable[(triple >> 12) & 0x3FU]);
			out.push_back((i + 1U < len) ? kTable[(triple >> 6) & 0x3FU] : '=');
			out.push_back((i + 2U < len) ? kTable[triple & 0x3FU] : '=');
		}
		return out;
	}

	/** 将 Base64 字符串解码到输出缓冲区，忽略空格、换行和制表符。 */
	static bool base64Decode(const std::string &input, std::vector<uint8_t> &out)
	{
		out.clear();
		if (input.empty())
		{
			return true;
		}
		auto decodeChar = [](char ch) -> int
		{
			if (ch >= 'A' && ch <= 'Z')
			{
				return ch - 'A';
			}
			if (ch >= 'a' && ch <= 'z')
			{
				return ch - 'a' + 26;
			}
			if (ch >= '0' && ch <= '9')
			{
				return ch - '0' + 52;
			}
			if (ch == '+')
			{
				return 62;
			}
			if (ch == '/')
			{
				return 63;
			}
			return -1;
		};
		out.reserve((input.size() * 3U) / 4U);
		uint32_t val = 0U;
		int valb = -8;
		for (std::size_t i = 0U; i < input.size(); ++i)
		{
			const char c = input[i];
			if (c == '=')
			{
				break;
			}
			if (c == ' ' || c == '\n' || c == '\r' || c == '\t')
			{
				continue;
			}
			const int d = decodeChar(c);
			if (d < 0)
			{
				return false;
			}
			val = (val << 6) | static_cast<uint32_t>(d);
			valb += 6;
			if (valb >= 0)
			{
				out.push_back(static_cast<uint8_t>((val >> valb) & 0xFFU));
				valb -= 8;
			}
		}
		return true;
	}
};

#endif
