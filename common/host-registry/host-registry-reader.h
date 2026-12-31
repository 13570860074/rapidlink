#ifndef RAPIDLINK_COMMON_HOST_REGISTRY_READER_H
#define RAPIDLINK_COMMON_HOST_REGISTRY_READER_H

#include "host-record.h"
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>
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

    namespace detail
    {
#ifdef _WIN32
        static const DWORD kWinLivenessLockOffset = 0x7FFFFFF0U;
        static const DWORD kWinContentLockOffset = 0x7FFFFFF1U;
#endif

        inline bool isProcessAlive(uint32_t pid)
        {
            if (pid == 0U)
            {
                return false;
            }
#ifdef _WIN32
            HANDLE handle = ::OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
            if (handle != NULL)
            {
                const DWORD waitResult = ::WaitForSingleObject(handle, 0U);
                ::CloseHandle(handle);
                return waitResult == WAIT_TIMEOUT;
            }
            if (::GetLastError() != ERROR_ACCESS_DENIED)
            {
                return false;
            }
            // 跨 UAC 边界无法申请 SYNCHRONIZE 时退回查询退出码，仍拒绝访问则保守视为存活。
            handle = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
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

#ifdef _WIN32
        inline std::wstring utf8ToWide(const std::string &utf8)
        {
            if (utf8.empty())
            {
                return std::wstring();
            }
            const int needed = ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), NULL, 0);
            if (needed <= 0)
            {
                return std::wstring();
            }
            std::wstring wide(static_cast<size_t>(needed), L'\0');
            ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), &wide[0], needed);
            return wide;
        }

        inline std::string wideToUtf8(const std::wstring &wide)
        {
            if (wide.empty())
            {
                return std::string();
            }
            const int needed = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), NULL, 0, NULL, NULL);
            if (needed <= 0)
            {
                return std::string();
            }
            std::string utf8(static_cast<size_t>(needed), '\0');
            ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), &utf8[0], needed, NULL, NULL);
            return utf8;
        }
#endif

        inline bool parseHostFileName(const std::string &name, uint32_t &outPid)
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
                if (stem[i] < '0' || stem[i] > '9')
                {
                    return false;
                }
                pidVal = pidVal * 10ULL + static_cast<uint64_t>(stem[i] - '0');
            }
            uint64_t portVal = 0ULL;
            for (size_t i = dash + 1U; i < stem.size(); ++i)
            {
                if (stem[i] < '0' || stem[i] > '9')
                {
                    return false;
                }
                portVal = portVal * 10ULL + static_cast<uint64_t>(stem[i] - '0');
            }
            if (pidVal == 0ULL || pidVal > 0xFFFFFFFFULL || portVal == 0ULL || portVal > 65535ULL)
            {
                return false;
            }
            outPid = static_cast<uint32_t>(pidVal);
            return true;
        }
    } // namespace detail

    /** 解析当前操作系统用户对应的本地宿主表目录路径 */
    inline std::string resolveHostsDirectory()
    {
#ifdef _WIN32
        // 环境变量与系统临时目录均使用宽字符接口，避免依赖进程的 ANSI 代码页。
        std::wstring base;
        const wchar_t *key = L"RAPIDLINK_RUNTIME_DIR";
        DWORD capacity = ::GetEnvironmentVariableW(key, NULL, 0);
        if (capacity != 0)
        {
            base.resize(capacity);
            const DWORD len = ::GetEnvironmentVariableW(key, &base[0], capacity);
            base.resize(len < capacity ? len : 0);
        }
        const bool custom = !base.empty();
        if (!custom)
        {
            capacity = ::GetTempPathW(0, NULL);
            base.resize(capacity);
            const DWORD len = capacity ? ::GetTempPathW(capacity, &base[0]) : 0;
            if (len > 0 && len < capacity)
            {
                base.resize(len);
            }
            else
            {
                base = L"C:\\Temp";
            }
        }
        while (base.size() > 1U && (base.back() == L'\\' || base.back() == L'/'))
        {
            base.pop_back();
        }
        return detail::wideToUtf8(base) + (custom ? "\\hosts" : "\\rapidlink\\hosts");
#else
        const char *envOverride = std::getenv("RAPIDLINK_RUNTIME_DIR");
        if (envOverride != NULL && envOverride[0] != '\0')
        {
            std::string base(envOverride);
            while (base.size() > 1U && (base.back() == '/' || base.back() == '\\'))
            {
                base.pop_back();
            }
            return base + "/hosts";
        }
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
                while (root.size() > 1U && root.back() == '/')
                {
                    root.pop_back();
                }
                return root + "/rapidlink/hosts";
            }
        }
#endif
        const char *tmpdir = std::getenv("TMPDIR");
        if (tmpdir != NULL && tmpdir[0] != '\0')
        {
            root = std::string(tmpdir);
            while (root.size() > 1U && root.back() == '/')
            {
                root.pop_back();
            }
        }
        else
        {
            root = "/tmp";
        }
        return root + "/rapidlink-" + std::to_string(uid) + "/hosts";
#endif
    }

    /** 枚举本机所有存活宿主（自动通过句柄锁探测清理崩溃残留的死文件） */
    inline std::vector<HostRecord> listLiveHosts()
    {
        std::vector<HostRecord> records;
        const std::string dirPath = resolveHostsDirectory();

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
            if (!detail::parseHostFileName(fileName, filePid))
            {
                continue;
            }
            const std::wstring fullWide = detail::utf8ToWide(dirPath + "\\" + fileName);
            HANDLE hFile = ::CreateFileW(
                fullWide.c_str(),
                GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                NULL,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL,
                NULL);
            if (hFile == INVALID_HANDLE_VALUE)
            {
                continue;
            }

            OVERLAPPED ovLive = {};
            ovLive.Offset = detail::kWinLivenessLockOffset;
            if (::LockFileEx(hFile, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ovLive))
            {
                ::UnlockFileEx(hFile, 0, 1, 0, &ovLive);
                ::CloseHandle(hFile);
                if (!detail::isProcessAlive(filePid))
                {
                    ::DeleteFileW(fullWide.c_str());
                }
                continue;
            }

            /** 仅存活锁冲突表示存在持锁者，内容正在更新时跳过本轮。 */
            OVERLAPPED ovRead = {};
            ovRead.Offset = detail::kWinContentLockOffset;
            if (::GetLastError() != ERROR_LOCK_VIOLATION ||
                !::LockFileEx(hFile, LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ovRead))
            {
                ::CloseHandle(hFile);
                continue;
            }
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
            ::UnlockFileEx(hFile, 0, 1, 0, &ovRead);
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
        struct dirent *entry = NULL;
        while ((entry = ::readdir(dir)) != NULL)
        {
            const std::string fileName(entry->d_name);
            uint32_t filePid = 0U;
            if (!detail::parseHostFileName(fileName, filePid))
            {
                continue;
            }
            const std::string fullPath = dirPath + "/" + fileName;
            int fd = ::open(fullPath.c_str(), O_RDWR | O_CLOEXEC);
            if (fd < 0)
            {
                fd = ::open(fullPath.c_str(), O_RDONLY | O_CLOEXEC);
            }
            if (fd < 0)
            {
                continue;
            }

            if (::flock(fd, LOCK_EX | LOCK_NB) == 0)
            {
                ::flock(fd, LOCK_UN);
                ::close(fd);
                if (!detail::isProcessAlive(filePid))
                {
                    ::unlink(fullPath.c_str());
                }
                continue;
            }
            /** fork 后子进程可能仍持有文件锁，锁冲突时还需确认原宿主进程存活。 */
            if ((errno != EWOULDBLOCK && errno != EAGAIN) || !detail::isProcessAlive(filePid))
            {
                ::close(fd);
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
            return a.hostPort == b.hostPort ? a.processId < b.processId : a.hostPort < b.hostPort;
        });
        return records;
    }
} // namespace rapidlink

#endif
