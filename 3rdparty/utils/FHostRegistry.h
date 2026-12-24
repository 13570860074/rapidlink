#ifndef RAPIDLINK_3RDPARTY_UTILS_FHOSTREGISTRY_H
#define RAPIDLINK_3RDPARTY_UTILS_FHOSTREGISTRY_H

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace rapidlink
{

/** 单个在线宿主注册记录（本地 .json 锁文件与 HTTP 信标共用数据模型） */
struct HostRecord
{
    int32_t hostPort = 0;
    uint32_t processId = 0U;
    uint32_t envelopeProtoVersion = 1U;
    std::string hostType;
    std::string domain = "default";
    std::vector<uint8_t> hostData;
};

/** 宿主自定义数据最大允许字节数（256 KB） */
static const uint32_t kMaxHostDataSize = 256U * 1024U;

namespace detail
{
#ifdef _WIN32
    static const DWORD kWinLivenessLockOffset = 0x7FFFFFF0U;
    static const DWORD kWinContentLockOffset = 0x7FFFFFF1U;
#endif

    inline uint32_t currentProcessId()
    {
#ifdef _WIN32
        return static_cast<uint32_t>(::GetCurrentProcessId());
#else
        return static_cast<uint32_t>(::getpid());
#endif
    }

    inline bool isProcessAlive(uint32_t pid)
    {
        if (pid == 0U)
        {
            return false;
        }
#ifdef _WIN32
        HANDLE handle = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
        if (handle != NULL)
        {
            DWORD exitCode = 0;
            const bool alive = (::GetExitCodeProcess(handle, &exitCode) != FALSE) && (exitCode == STILL_ACTIVE);
            ::CloseHandle(handle);
            return alive;
        }
        return ::GetLastError() == ERROR_ACCESS_DENIED;
#else
        return (::kill(static_cast<pid_t>(pid), 0) == 0) || (errno == EPERM);
#endif
    }

    inline bool isValidPrintableUtf8(const std::vector<uint8_t> &bytes)
    {
        size_t i = 0U;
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
                if (i + 2U >= bytes.size() ||
                    (bytes[i + 1U] & 0xC0U) != 0x80U ||
                    (bytes[i + 2U] & 0xC0U) != 0x80U)
                {
                    return false;
                }
                i += 3U;
            }
            else if ((c & 0xF8U) == 0xF0U)
            {
                if (i + 3U >= bytes.size() || c > 0xF4U ||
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

    inline std::string base64Encode(const uint8_t *data, size_t len)
    {
        static const char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        out.reserve(((len + 2U) / 3U) * 4U);
        for (size_t i = 0U; i < len; i += 3U)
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

    inline bool base64Decode(const std::string &input, std::vector<uint8_t> &out)
    {
        out.clear();
        if (input.empty())
        {
            return true;
        }
        auto decodeChar = [](char ch) -> int {
            if (ch >= 'A' && ch <= 'Z') return ch - 'A';
            if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
            if (ch >= '0' && ch <= '9') return ch - '0' + 52;
            if (ch == '+') return 62;
            if (ch == '/') return 63;
            return -1;
        };
        out.reserve((input.size() * 3U) / 4U);
        uint32_t val = 0U;
        int valb = -8;
        for (size_t i = 0U; i < input.size(); ++i)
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

    inline void appendJsonEscaped(std::string &out, const char *str, size_t len)
    {
        out.push_back('"');
        for (size_t i = 0U; i < len; ++i)
        {
            const unsigned char c = static_cast<unsigned char>(str[i]);
            switch (c)
            {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20U)
                {
                    char hex[8];
                    std::snprintf(hex, sizeof(hex), "\\u%04x", static_cast<unsigned int>(c));
                    out += hex;
                }
                else
                {
                    out.push_back(static_cast<char>(c));
                }
                break;
            }
        }
        out.push_back('"');
    }

    inline std::string serializeHostRecordJson(const HostRecord &rec)
    {
        std::string out;
        out.reserve(256U + rec.hostData.size() * 2U);
        out += "{\"hostPort\":";
        out += std::to_string(rec.hostPort);
        out += ",\"hostType\":";
        appendJsonEscaped(out, rec.hostType.data(), rec.hostType.size());
        out += ",\"processId\":";
        out += std::to_string(rec.processId);
        out += ",\"envelopeProtoVersion\":";
        out += std::to_string(rec.envelopeProtoVersion);
        out += ",\"domain\":";
        appendJsonEscaped(out, rec.domain.data(), rec.domain.size());
        if (!rec.hostData.empty())
        {
            if (isValidPrintableUtf8(rec.hostData))
            {
                out += ",\"hostData\":";
                appendJsonEscaped(out, reinterpret_cast<const char *>(rec.hostData.data()), rec.hostData.size());
                out += ",\"hostDataEncoding\":\"utf8\"";
            }
            else
            {
                const std::string b64 = base64Encode(rec.hostData.data(), rec.hostData.size());
                out += ",\"hostData\":";
                appendJsonEscaped(out, b64.data(), b64.size());
                out += ",\"hostDataEncoding\":\"base64\"";
            }
        }
        out += "}";
        return out;
    }

    inline void skipWs(const std::string &s, size_t &i)
    {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n'))
        {
            ++i;
        }
    }

    inline bool parseJsonString(const std::string &s, size_t &i, std::string &out)
    {
        out.clear();
        skipWs(s, i);
        if (i >= s.size() || s[i] != '"')
        {
            return false;
        }
        ++i;
        while (i < s.size())
        {
            const char c = s[i++];
            if (c == '"')
            {
                return true;
            }
            if (c == '\\')
            {
                if (i >= s.size())
                {
                    return false;
                }
                const char esc = s[i++];
                switch (esc)
                {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u':
                {
                    if (i + 4U > s.size())
                    {
                        return false;
                    }
                    unsigned int code = 0U;
                    for (size_t k = 0U; k < 4U; ++k)
                    {
                        const char h = s[i + k];
                        code <<= 4U;
                        if (h >= '0' && h <= '9') code |= static_cast<unsigned int>(h - '0');
                        else if (h >= 'a' && h <= 'f') code |= static_cast<unsigned int>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') code |= static_cast<unsigned int>(h - 'A' + 10);
                        else return false;
                    }
                    i += 4U;
                    if (code <= 0x7FU)
                    {
                        out.push_back(static_cast<char>(code));
                    }
                    else if (code <= 0x7FFU)
                    {
                        out.push_back(static_cast<char>(0xC0U | ((code >> 6U) & 0x1FU)));
                        out.push_back(static_cast<char>(0x80U | (code & 0x3FU)));
                    }
                    else
                    {
                        out.push_back(static_cast<char>(0xE0U | ((code >> 12U) & 0x0FU)));
                        out.push_back(static_cast<char>(0x80U | ((code >> 6U) & 0x3FU)));
                        out.push_back(static_cast<char>(0x80U | (code & 0x3FU)));
                    }
                    break;
                }
                default:
                    return false;
                }
            }
            else
            {
                out.push_back(c);
            }
        }
        return false;
    }

    inline bool parseJsonInt64(const std::string &s, size_t &i, int64_t &out)
    {
        skipWs(s, i);
        if (i >= s.size())
        {
            return false;
        }
        bool neg = false;
        if (s[i] == '-')
        {
            neg = true;
            ++i;
        }
        if (i >= s.size() || s[i] < '0' || s[i] > '9')
        {
            return false;
        }
        uint64_t val = 0ULL;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9')
        {
            val = val * 10ULL + static_cast<uint64_t>(s[i] - '0');
            ++i;
        }
        out = neg ? -static_cast<int64_t>(val) : static_cast<int64_t>(val);
        return true;
    }

    inline bool skipJsonValue(const std::string &s, size_t &i)
    {
        skipWs(s, i);
        if (i >= s.size())
        {
            return false;
        }
        if (s[i] == '"')
        {
            std::string dummy;
            return parseJsonString(s, i, dummy);
        }
        if (s[i] == '{' || s[i] == '[')
        {
            const char openCh = s[i];
            const char closeCh = (openCh == '{') ? '}' : ']';
            int depth = 0;
            while (i < s.size())
            {
                if (s[i] == '"')
                {
                    std::string dummy;
                    if (!parseJsonString(s, i, dummy)) return false;
                    continue;
                }
                if (s[i] == openCh) ++depth;
                else if (s[i] == closeCh)
                {
                    if (--depth == 0)
                    {
                        ++i;
                        return true;
                    }
                }
                ++i;
            }
            return false;
        }
        while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']' &&
               s[i] != ' ' && s[i] != '\t' && s[i] != '\r' && s[i] != '\n')
        {
            ++i;
        }
        return true;
    }

    inline bool parseHostRecordJson(const std::string &raw, HostRecord &out)
    {
        out = HostRecord{};
        size_t i = 0U;
        skipWs(raw, i);
        if (i >= raw.size() || raw[i] != '{')
        {
            return false;
        }
        ++i;

        bool hasPort = false;
        bool hasPid = false;
        std::string hostDataRaw;
        std::string hostDataEncoding = "utf8";

        for (;;)
        {
            skipWs(raw, i);
            if (i >= raw.size())
            {
                return false;
            }
            if (raw[i] == '}')
            {
                ++i;
                break;
            }
            std::string key;
            if (!parseJsonString(raw, i, key))
            {
                return false;
            }
            skipWs(raw, i);
            if (i >= raw.size() || raw[i] != ':')
            {
                return false;
            }
            ++i;
            skipWs(raw, i);

            if (key == "hostPort")
            {
                int64_t v = 0;
                if (!parseJsonInt64(raw, i, v)) return false;
                out.hostPort = static_cast<int32_t>(v);
                hasPort = (out.hostPort > 0);
            }
            else if (key == "processId")
            {
                int64_t v = 0;
                if (!parseJsonInt64(raw, i, v) || v < 0) return false;
                out.processId = static_cast<uint32_t>(v);
                hasPid = (out.processId > 0U);
            }
            else if (key == "envelopeProtoVersion")
            {
                int64_t v = 1;
                if (!parseJsonInt64(raw, i, v) || v <= 0) return false;
                out.envelopeProtoVersion = static_cast<uint32_t>(v);
            }
            else if (key == "hostType")
            {
                if (!parseJsonString(raw, i, out.hostType)) return false;
            }
            else if (key == "domain")
            {
                if (!parseJsonString(raw, i, out.domain)) return false;
            }
            else if (key == "hostData")
            {
                if (!parseJsonString(raw, i, hostDataRaw)) return false;
            }
            else if (key == "hostDataEncoding")
            {
                if (!parseJsonString(raw, i, hostDataEncoding)) return false;
            }
            else
            {
                if (!skipJsonValue(raw, i)) return false;
            }

            skipWs(raw, i);
            if (i < raw.size() && raw[i] == ',')
            {
                ++i;
                continue;
            }
            if (i < raw.size() && raw[i] == '}')
            {
                ++i;
                break;
            }
            return false;
        }

        if (!hasPort || !hasPid)
        {
            return false;
        }
        if (out.domain.empty())
        {
            out.domain = "default";
        }
        if (!hostDataRaw.empty())
        {
            if (hostDataEncoding == "base64")
            {
                if (!base64Decode(hostDataRaw, out.hostData))
                {
                    return false;
                }
            }
            else
            {
                out.hostData.assign(
                    reinterpret_cast<const uint8_t *>(hostDataRaw.data()),
                    reinterpret_cast<const uint8_t *>(hostDataRaw.data()) + hostDataRaw.size());
            }
        }
        return true;
    }

#ifdef _WIN32
    inline std::wstring utf8ToWide(const std::string &utf8)
    {
        if (utf8.empty()) return std::wstring();
        const int needed = ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), NULL, 0);
        if (needed <= 0) return std::wstring();
        std::wstring wide(static_cast<size_t>(needed), L'\0');
        ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), &wide[0], needed);
        return wide;
    }

    inline std::string wideToUtf8(const std::wstring &wide)
    {
        if (wide.empty()) return std::string();
        const int needed = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), NULL, 0, NULL, NULL);
        if (needed <= 0) return std::string();
        std::string utf8(static_cast<size_t>(needed), '\0');
        ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), &utf8[0], needed, NULL, NULL);
        return utf8;
    }
#endif

    inline bool ensureDirectoryTree(const std::string &dirPath)
    {
        if (dirPath.empty())
        {
            return false;
        }
#ifdef _WIN32
        std::wstring wpath = utf8ToWide(dirPath);
        for (size_t i = 0U; i < wpath.size(); ++i)
        {
            if (wpath[i] == L'/') wpath[i] = L'\\';
        }
        for (size_t i = 1U; i <= wpath.size(); ++i)
        {
            if (i == wpath.size() || wpath[i] == L'\\')
            {
                if (i == 2U && wpath[1] == L':')
                {
                    continue;
                }
                const std::wstring sub = wpath.substr(0U, i);
                if (!::CreateDirectoryW(sub.c_str(), NULL))
                {
                    const DWORD err = ::GetLastError();
                    if (err != ERROR_ALREADY_EXISTS)
                    {
                        return false;
                    }
                }
            }
        }
        return true;
#else
        for (size_t i = 1U; i <= dirPath.size(); ++i)
        {
            if (i == dirPath.size() || dirPath[i] == '/')
            {
                const std::string sub = dirPath.substr(0U, i);
                if (::mkdir(sub.c_str(), 0700) != 0 && errno != EEXIST)
                {
                    struct stat st = {};
                    if (::stat(sub.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
                    {
                        return false;
                    }
                }
            }
        }
        return true;
#endif
    }

    inline bool parseHostFileName(const std::string &name, uint32_t &outPid, int32_t &outPort)
    {
        if (name.size() < 8U || name.substr(name.size() - 5U) != ".json")
        {
            return false;
        }
        const std::string stem = name.substr(0U, name.size() - 5U);
        const size_t dash = stem.find('-');
        if (dash == std::string::npos || dash == 0U || dash + 1U >= stem.size())
        {
            return false;
        }
        uint64_t pidVal = 0ULL;
        for (size_t i = 0U; i < dash; ++i)
        {
            if (stem[i] < '0' || stem[i] > '9') return false;
            pidVal = pidVal * 10ULL + static_cast<uint64_t>(stem[i] - '0');
        }
        uint64_t portVal = 0ULL;
        for (size_t i = dash + 1U; i < stem.size(); ++i)
        {
            if (stem[i] < '0' || stem[i] > '9') return false;
            portVal = portVal * 10ULL + static_cast<uint64_t>(stem[i] - '0');
        }
        if (pidVal == 0ULL || pidVal > 0xFFFFFFFFULL || portVal == 0ULL || portVal > 65535ULL)
        {
            return false;
        }
        outPid = static_cast<uint32_t>(pidVal);
        outPort = static_cast<int32_t>(portVal);
        return true;
    }
} // namespace detail

/** 归一化 domain 名称（空串归一为 "default"，过滤路径危险字符，最长 64 字符） */
inline std::string normalizeDomain(const std::string &domain)
{
    std::string out;
    out.reserve(domain.size());
    for (size_t i = 0U; i < domain.size() && out.size() < 64U; ++i)
    {
        const char c = domain[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')
        {
            out.push_back(c);
        }
        else
        {
            out.push_back('_');
        }
    }
    while (!out.empty() && out.front() == '.')
    {
        out.erase(out.begin());
    }
    if (out.empty())
    {
        return "default";
    }
    return out;
}

/** 宿主默认监听端口区间（12500..12529，每条 WebSocket 均在同端口提供对应 HTTP 能力） */
static const uint16_t kHostPortStart = 12500U;
static const uint16_t kHostPortEnd = 12529U;

/** 解析当前操作系统用户与指定 domain 对应的本地宿主表目录路径 */
inline std::string resolveHostsDirectory(const std::string &domain)
{
    const std::string norm = normalizeDomain(domain);
    const char *envOverride = std::getenv("RAPIDLINK_RUNTIME_DIR");
    if (envOverride != NULL && envOverride[0] != '\0')
    {
        std::string base(envOverride);
        while (base.size() > 1U && (base.back() == '/' || base.back() == '\\'))
        {
            base.pop_back();
        }
#ifdef _WIN32
        return base + "\\" + norm + "\\hosts";
#else
        return base + "/" + norm + "/hosts";
#endif
    }

#ifdef _WIN32
    wchar_t tempBuf[MAX_PATH + 1] = {};
    const DWORD len = ::GetTempPathW(MAX_PATH, tempBuf);
    std::string base = (len > 0U && len <= MAX_PATH) ? detail::wideToUtf8(std::wstring(tempBuf, len)) : "C:\\Temp\\";
    while (!base.empty() && (base.back() == '\\' || base.back() == '/'))
    {
        base.pop_back();
    }
    return base + "\\rapidlink\\" + norm + "\\hosts";
#else
    const unsigned long uid = static_cast<unsigned long>(::geteuid());
    std::string root;
#if defined(__linux__)
    const char *xdg = std::getenv("XDG_RUNTIME_DIR");
    if (xdg != NULL && xdg[0] != '\0')
    {
        struct stat st = {};
        if (::stat(xdg, &st) == 0 && S_ISDIR(st.st_mode))
        {
            root = std::string(xdg);
            while (root.size() > 1U && root.back() == '/') root.pop_back();
            return root + "/rapidlink/" + norm + "/hosts";
        }
    }
#endif
    const char *tmpdir = std::getenv("TMPDIR");
    if (tmpdir != NULL && tmpdir[0] != '\0')
    {
        root = std::string(tmpdir);
        while (root.size() > 1U && root.back() == '/') root.pop_back();
    }
    else
    {
        root = "/tmp";
    }
    return root + "/rapidlink-" + std::to_string(uid) + "/" + norm + "/hosts";
#endif
}

/** 枚举指定 domain 下所有存活宿主（自动通过句柄锁探测清理崩溃残留的死文件） */
inline std::vector<HostRecord> listLiveHosts(const std::string &domain = "default")
{
    std::vector<HostRecord> records;
    const std::string norm = normalizeDomain(domain);
    const std::string dirPath = resolveHostsDirectory(norm);

#ifdef _WIN32
    const std::wstring pattern = detail::utf8ToWide(dirPath + "\\*.json");
    WIN32_FIND_DATAW findData = {};
    HANDLE findHandle = ::FindFirstFileW(pattern.c_str(), &findData);
    if (findHandle == INVALID_HANDLE_VALUE)
    {
        return records;
    }
    do
    {
        if ((findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0U)
        {
            continue;
        }
        const std::string fileName = detail::wideToUtf8(findData.cFileName);
        uint32_t filePid = 0U;
        int32_t filePort = 0;
        if (!detail::parseHostFileName(fileName, filePid, filePort))
        {
            continue;
        }
        const std::wstring fullWide = detail::utf8ToWide(dirPath + "\\" + fileName);
        HANDLE hFile = ::CreateFileW(
            fullWide.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            NULL,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            NULL);
        bool canWrite = true;
        if (hFile == INVALID_HANDLE_VALUE)
        {
            canWrite = false;
            hFile = ::CreateFileW(
                fullWide.c_str(),
                GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                NULL,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL,
                NULL);
        }
        if (hFile == INVALID_HANDLE_VALUE)
        {
            continue;
        }

        OVERLAPPED ovLive = {};
        ovLive.Offset = detail::kWinLivenessLockOffset;
        if (canWrite && ::LockFileEx(hFile, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ovLive))
        {
            ::UnlockFileEx(hFile, 0, 1, 0, &ovLive);
            ::CloseHandle(hFile);
            if (!detail::isProcessAlive(filePid))
            {
                ::DeleteFileW(fullWide.c_str());
            }
            continue;
        }

        OVERLAPPED ovRead = {};
        ovRead.Offset = detail::kWinContentLockOffset;
        const BOOL lockedRead = ::LockFileEx(hFile, 0, 0, 1, 0, &ovRead);
        LARGE_INTEGER fileSize = {};
        std::string raw;
        if (::GetFileSizeEx(hFile, &fileSize) && fileSize.QuadPart > 0 && fileSize.QuadPart <= 1024 * 1024)
        {
            raw.resize(static_cast<size_t>(fileSize.QuadPart));
            DWORD bytesRead = 0;
            ::SetFilePointer(hFile, 0, NULL, FILE_BEGIN);
            if (!::ReadFile(hFile, &raw[0], static_cast<DWORD>(raw.size()), &bytesRead, NULL))
            {
                raw.clear();
            }
            else
            {
                raw.resize(bytesRead);
            }
        }
        if (lockedRead)
        {
            ::UnlockFileEx(hFile, 0, 1, 0, &ovRead);
        }
        ::CloseHandle(hFile);

        HostRecord rec;
        if (!raw.empty() && detail::parseHostRecordJson(raw, rec))
        {
            records.push_back(std::move(rec));
        }
    } while (::FindNextFileW(findHandle, &findData));
    ::FindClose(findHandle);
#else
    DIR *dir = ::opendir(dirPath.c_str());
    if (dir == NULL)
    {
        return records;
    }
    const time_t nowSec = std::time(NULL);
    struct dirent *entry = NULL;
    while ((entry = ::readdir(dir)) != NULL)
    {
        const std::string fileName(entry->d_name);
        uint32_t filePid = 0U;
        int32_t filePort = 0;
        if (!detail::parseHostFileName(fileName, filePid, filePort))
        {
            continue;
        }
        const std::string fullPath = dirPath + "/" + fileName;
        int fd = ::open(fullPath.c_str(), O_RDWR);
        bool openedRdwr = true;
        if (fd < 0)
        {
            openedRdwr = false;
            fd = ::open(fullPath.c_str(), O_RDONLY);
        }
        if (fd < 0)
        {
            continue;
        }

        if (::flock(fd, LOCK_EX | LOCK_NB) == 0)
        {
            struct stat st = {};
            const bool oldEnough = (::fstat(fd, &st) == 0) && (nowSec - st.st_mtime >= 1);
            ::flock(fd, LOCK_UN);
            ::close(fd);
            if (!detail::isProcessAlive(filePid) || (openedRdwr && oldEnough && !detail::isProcessAlive(filePid)))
            {
                ::unlink(fullPath.c_str());
            }
            continue;
        }

        std::string raw;
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            raw.clear();
            struct stat st = {};
            if (::fstat(fd, &st) == 0 && st.st_size > 0 && st.st_size <= 1024 * 1024)
            {
                raw.resize(static_cast<size_t>(st.st_size));
                const ssize_t n = ::pread(fd, &raw[0], raw.size(), 0);
                if (n > 0)
                {
                    raw.resize(static_cast<size_t>(n));
                }
                else
                {
                    raw.clear();
                }
            }
            HostRecord rec;
            if (!raw.empty() && detail::parseHostRecordJson(raw, rec))
            {
                records.push_back(std::move(rec));
                break;
            }
            if (attempt == 0)
            {
                ::usleep(50);
            }
        }
        ::close(fd);
    }
    ::closedir(dir);
#endif

    std::sort(records.begin(), records.end(), [](const HostRecord &a, const HostRecord &b) {
        if (a.hostPort != b.hostPort) return a.hostPort < b.hostPort;
        return a.processId < b.processId;
    });
    return records;
}

/** 读取指定 domain 下所有存活宿主并编码为 JSON 字符串（含 hosts 与兼容 apps 字段） */
inline std::string readLiveHostsJson(const std::string &domain = "default")
{
    const std::string norm = normalizeDomain(domain);
    const std::vector<HostRecord> hosts = listLiveHosts(norm);

    std::string itemsJson;
    for (size_t i = 0U; i < hosts.size(); ++i)
    {
        if (i > 0U)
        {
            itemsJson.push_back(',');
        }
        itemsJson += detail::serializeHostRecordJson(hosts[i]);
    }

    std::string out;
    out.reserve(128U + itemsJson.size() * 2U);
    out += "{\"magic\":\"RAPIDLINK_V1\",\"domain\":";
    detail::appendJsonEscaped(out, norm.data(), norm.size());
    out += ",\"hosts\":[";
    out += itemsJson;
    out += "]}";
    return out;
}

/**
 * 宿主侧单实例注册表写入器：
 * 在 <temp>/rapidlink/<domain>/hosts/<pid>-<port>.json 上创建并持有操作系统文件句柄锁，
 * 支持运行期动态更新 hostType、domain 与自定义 hostData，析构或进程崩溃时自动释放锁。
 */
class HostRegistryWriter
{
public:
    HostRegistryWriter()
        : m_domain("default"),
          m_port(0),
          m_envelopeVersion(1U),
          m_activePort(0)
#ifdef _WIN32
          ,
          m_handle(INVALID_HANDLE_VALUE)
#else
          ,
          m_fd(-1)
#endif
    {
    }

    ~HostRegistryWriter()
    {
        this->close();
    }

    HostRegistryWriter(const HostRegistryWriter &) = delete;
    HostRegistryWriter &operator=(const HostRegistryWriter &) = delete;

    void setDomain(const std::string &domain)
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        this->m_domain = normalizeDomain(domain);
        this->syncLocked();
    }

    std::string domain() const
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        return this->m_domain;
    }

    void setHostType(const std::string &hostType)
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        this->m_hostType = hostType;
        this->syncLocked();
    }

    std::string hostType() const
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        return this->m_hostType;
    }

    void setPort(int32_t port)
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        this->m_port = port;
        this->syncLocked();
    }

    int32_t port() const
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        return this->m_port;
    }

    void setEnvelopeVersion(uint32_t version)
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        this->m_envelopeVersion = version > 0U ? version : 1U;
        this->syncLocked();
    }

    bool setHostData(const uint8_t *data, uint32_t len)
    {
        if (len > kMaxHostDataSize || (len > 0U && data == NULL))
        {
            return false;
        }
        std::lock_guard<std::mutex> lock(this->m_mutex);
        if (len == 0U)
        {
            this->m_hostData.clear();
        }
        else
        {
            this->m_hostData.assign(data, data + len);
        }
        this->syncLocked();
        return true;
    }

    std::vector<uint8_t> hostData() const
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        return this->m_hostData;
    }

    bool sync()
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        return this->syncLocked();
    }

    void close()
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        this->m_port = 0;
        this->closeFileLocked(true);
    }

private:
    bool syncLocked()
    {
        if (this->m_port <= 0)
        {
            return false;
        }

        const std::string targetDomain = normalizeDomain(this->m_domain);
        const bool needReopen =
#ifdef _WIN32
            (this->m_handle == INVALID_HANDLE_VALUE)
#else
            (this->m_fd < 0)
#endif
            || (this->m_activeDomain != targetDomain) || (this->m_activePort != this->m_port);

        if (needReopen)
        {
            this->closeFileLocked(true);
            const std::string dirPath = resolveHostsDirectory(targetDomain);
            const uint32_t pid = detail::currentProcessId();
            const std::string fileName = std::to_string(pid) + "-" + std::to_string(this->m_port) + ".json";
#ifdef _WIN32
            const std::string fullPath = dirPath + "\\" + fileName;
#else
            const std::string fullPath = dirPath + "/" + fileName;
#endif
            if (!this->openAndLockFileLocked(dirPath, fullPath))
            {
                return false;
            }
            this->m_activeDomain = targetDomain;
            this->m_activePort = this->m_port;
            this->m_filePath = fullPath;
        }

        HostRecord rec;
        rec.hostPort = this->m_port;
        rec.hostType = this->m_hostType;
        rec.processId = detail::currentProcessId();
        rec.envelopeProtoVersion = this->m_envelopeVersion;
        rec.domain = targetDomain;
        rec.hostData = this->m_hostData;

        const std::string json = detail::serializeHostRecordJson(rec) + "\n";
        return this->writeContentLocked(json);
    }

    bool openAndLockFileLocked(const std::string &dirPath, const std::string &filePath)
    {
        if (!detail::ensureDirectoryTree(dirPath))
        {
            return false;
        }
#ifdef _WIN32
        const std::wstring wpath = detail::utf8ToWide(filePath);
        HANDLE h = ::CreateFileW(
            wpath.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            NULL,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            NULL);
        if (h == INVALID_HANDLE_VALUE)
        {
            return false;
        }
        OVERLAPPED ov = {};
        ov.Offset = detail::kWinLivenessLockOffset;
        if (!::LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ov))
        {
            ::CloseHandle(h);
            return false;
        }
        this->m_handle = h;
        return true;
#else
        const int fd = ::open(filePath.c_str(), O_RDWR | O_CREAT, 0600);
        if (fd < 0)
        {
            return false;
        }
        if (::flock(fd, LOCK_EX | LOCK_NB) != 0)
        {
            ::close(fd);
            return false;
        }
        this->m_fd = fd;
        return true;
#endif
    }

    bool writeContentLocked(const std::string &jsonContent)
    {
#ifdef _WIN32
        if (this->m_handle == INVALID_HANDLE_VALUE)
        {
            return false;
        }
        HANDLE h = static_cast<HANDLE>(this->m_handle);
        OVERLAPPED ovWrite = {};
        ovWrite.Offset = detail::kWinContentLockOffset;
        const BOOL locked = ::LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &ovWrite);
        ::SetFilePointer(h, 0, NULL, FILE_BEGIN);
        DWORD written = 0;
        const BOOL ok = ::WriteFile(h, jsonContent.data(), static_cast<DWORD>(jsonContent.size()), &written, NULL) &&
                        (written == static_cast<DWORD>(jsonContent.size()));
        ::SetEndOfFile(h);
        if (locked)
        {
            ::UnlockFileEx(h, 0, 1, 0, &ovWrite);
        }
        return ok != FALSE;
#else
        if (this->m_fd < 0)
        {
            return false;
        }
        const ssize_t n = ::pwrite(this->m_fd, jsonContent.data(), jsonContent.size(), 0);
        if (n != static_cast<ssize_t>(jsonContent.size()))
        {
            return false;
        }
        (void)::ftruncate(this->m_fd, static_cast<off_t>(jsonContent.size()));
        return true;
#endif
    }

    void closeFileLocked(bool removeFile)
    {
#ifdef _WIN32
        if (this->m_handle != INVALID_HANDLE_VALUE)
        {
            HANDLE h = static_cast<HANDLE>(this->m_handle);
            if (removeFile && !this->m_filePath.empty())
            {
                const std::wstring wpath = detail::utf8ToWide(this->m_filePath);
                ::DeleteFileW(wpath.c_str());
            }
            OVERLAPPED ov = {};
            ov.Offset = detail::kWinLivenessLockOffset;
            ::UnlockFileEx(h, 0, 1, 0, &ov);
            ::CloseHandle(h);
            this->m_handle = INVALID_HANDLE_VALUE;
        }
#else
        if (this->m_fd >= 0)
        {
            if (removeFile && !this->m_filePath.empty())
            {
                ::unlink(this->m_filePath.c_str());
            }
            ::flock(this->m_fd, LOCK_UN);
            ::close(this->m_fd);
            this->m_fd = -1;
        }
#endif
        this->m_filePath.clear();
        this->m_activeDomain.clear();
        this->m_activePort = 0;
    }

private:
    mutable std::mutex m_mutex;
    std::string m_domain;
    std::string m_hostType;
    int32_t m_port;
    uint32_t m_envelopeVersion;
    std::vector<uint8_t> m_hostData;

    std::string m_activeDomain;
    int32_t m_activePort;
    std::string m_filePath;
#ifdef _WIN32
    void *m_handle;
#else
    int m_fd;
#endif
};

} // namespace rapidlink

#endif
