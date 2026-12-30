#ifndef RAPIDLINK_HOST_REGISTRY_WRITER_H
#define RAPIDLINK_HOST_REGISTRY_WRITER_H

#include "host-registry/host-registry-reader.h"

namespace rapidlink
{
    namespace detail
    {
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
                if (wpath[i] == L'/')
                {
                    wpath[i] = L'\\';
                }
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
    } // namespace detail

    /** 注册文件的句柄和存活锁由宿主持有。调用方用同一把锁串行发布内存中的宿主信息。 */
    class HostRegistryWriter
    {
    public:
        HostRegistryWriter() = default;
        ~HostRegistryWriter() { this->close(); }
        HostRegistryWriter(const HostRegistryWriter &) = delete;
        HostRegistryWriter &operator=(const HostRegistryWriter &) = delete;

        bool publish(const HostRecord &record)
        {
            if (record.hostPort <= 0)
            {
                return false;
            }
            if (this->m_activePort != record.hostPort || !this->ownsFile())
            {
                this->close();
                const std::string dir = resolveHostsDirectory();
                const std::string name = std::to_string(record.processId) + "-" + std::to_string(record.hostPort) + ".json";
#ifdef _WIN32
                const std::string path = dir + "\\" + name;
#else
                const std::string path = dir + "/" + name;
#endif
                if (!this->openAndLockFileLocked(dir, path))
                {
                    return false;
                }
                this->m_activePort = record.hostPort;
                this->m_filePath = path;
            }
            return this->writeContentLocked(detail::serializeHostRecordJson(record) + "\n");
        }

    private:
        /** 临时目录被清理后，旧句柄仍可写入，但已不对应当前路径。 */
        bool ownsFile() const
        {
#ifdef _WIN32
            if (this->m_handle == INVALID_HANDLE_VALUE)
            {
                return false;
            }
            FILE_STANDARD_INFO info = {};
            return ::GetFileInformationByHandleEx(this->m_handle, FileStandardInfo, &info, sizeof(info)) &&
                   !info.DeletePending && info.NumberOfLinks != 0;
#else
            struct stat held = {}, current = {};
            return this->m_fd >= 0 && ::fstat(this->m_fd, &held) == 0 &&
                   ::stat(this->m_filePath.c_str(), &current) == 0 &&
                   held.st_dev == current.st_dev && held.st_ino == current.st_ino;
#endif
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
                OPEN_ALWAYS,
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
            const int fd = ::open(filePath.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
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
            if (!::LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ovWrite))
            {
                return false;
            }
            DWORD written = 0;
            const BOOL ok = ::SetFilePointer(h, 0, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
                            ::WriteFile(h, jsonContent.data(), static_cast<DWORD>(jsonContent.size()), &written, NULL) &&
                            written == static_cast<DWORD>(jsonContent.size()) && ::SetEndOfFile(h);
            ::UnlockFileEx(h, 0, 1, 0, &ovWrite);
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
            return ::ftruncate(this->m_fd, static_cast<off_t>(jsonContent.size())) == 0;
#endif
        }

    public:
        void close()
        {
#ifdef _WIN32
            if (this->m_handle != INVALID_HANDLE_VALUE)
            {
                HANDLE h = static_cast<HANDLE>(this->m_handle);
                if (this->ownsFile())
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
                if (this->ownsFile())
                {
                    ::unlink(this->m_filePath.c_str());
                }
                ::flock(this->m_fd, LOCK_UN);
                ::close(this->m_fd);
                this->m_fd = -1;
            }
#endif
            this->m_filePath.clear();
            this->m_activePort = 0;
        }

    private:
        int32_t m_activePort = 0;
        std::string m_filePath;
#ifdef _WIN32
        HANDLE m_handle = INVALID_HANDLE_VALUE;
#else
        int m_fd = -1;
#endif
    };

} // namespace rapidlink

#endif
