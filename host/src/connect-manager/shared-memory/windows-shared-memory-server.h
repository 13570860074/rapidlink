#ifndef FWINDOWS_SHARED_MEMORY_SERVER_H
#define FWINDOWS_SHARED_MEMORY_SERVER_H

#ifdef _WIN32

#include "shared-memory-server.h"
#include "shared-memory/native-layout.h"
#include <atomic>
#include <windows.h>

namespace rapidlink
{

    /** Windows 共享内存服务端：CreateFileMappingW 双向单槽 + 自动复位 Event 按需唤醒 */
    class FWindowsSharedMemoryServer : public FSharedMemoryServer
    {
      public:
        FWindowsSharedMemoryServer();
        ~FWindowsSharedMemoryServer() override;

        /** 创建文件映射与跨进程唤醒事件 */
        bool listen(const uint32_t &client) override;

        /** 非阻塞读取请求槽位并分发完整消息 */
        bool poll() override;

        /** 无锁检查请求槽位是否有未消费数据 */
        bool hasReadableData() const override;

        /** 设置服务端休眠门控位（Interlocked 全屏障防丢失唤醒） */
        void setRequestWaiting(bool waiting) override;

        /** 阻塞等待客户端跨进程 Event 唤醒 */
        bool waitForRequest() override;

        /** 回复槽归还后复用请求事件唤醒宿主。 */
        void notifyWhenReplyWritable() override;

        /** 主动触发 Event 唤醒等待线程（用于关闭退出） */
        void wakeRequestWaiter() override;

        /** 映射是否仍有效 */
        bool isOpen() const override;

        /** 解除映射并关闭内核句柄 */
        void close() override;

        /** 非阻塞两段式散聚写入回复槽位（包头 + 负载直写共享内存） */
        bool sendBinaryParts(const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen) override;

      private:
        using FSharedMemory = shm::NativeLayout;

        /** 文件映射内核句柄 */
        HANDLE m_mapping;

        /** 跨进程自动复位请求唤醒事件句柄 */
        HANDLE m_reqEvent;

        /** 跨进程自动复位回复唤醒事件句柄 */
        HANDLE m_replyEvent;

        /** 共享内存映射首地址（原子指针支持无锁读取状态） */
        std::atomic<FSharedMemory *> m_memory;
    };
} // namespace rapidlink

#endif

#endif
