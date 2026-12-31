#ifndef FPOSIX_SHARED_MEMORY_SERVER_H
#define FPOSIX_SHARED_MEMORY_SERVER_H

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)

#include "shared-memory-server.h"
#include "shared-memory/native-layout.h"
#include <atomic>
#include <semaphore.h>

namespace rapidlink
{

    /** POSIX 共享内存服务端（macOS / Linux 共用）：shm_open + mmap 双向单槽 + 命名信号量按需唤醒 */
    class FPosixSharedMemoryServer : public FSharedMemoryServer
    {
      public:
        FPosixSharedMemoryServer();
        ~FPosixSharedMemoryServer() override;

        /** 创建独占共享内存映射与跨进程唤醒信号量 */
        bool listen(const uint32_t &client) override;

        /** 非阻塞读取请求槽位并分发完整消息 */
        bool poll() override;

        /** 无锁检查请求槽位是否有未消费数据 */
        bool hasReadableData() const override;

        /** 设置服务端休眠门控位（SEQ_CST 屏障防丢失唤醒） */
        void setRequestWaiting(bool waiting) override;

        /** 阻塞等待客户端跨进程信号量唤醒 */
        bool waitForRequest() override;

        /** 回复槽归还后复用请求事件唤醒宿主。 */
        void notifyWhenReplyWritable() override;

        /** 主动触发信号量唤醒等待线程（用于关闭退出） */
        void wakeRequestWaiter() override;

        /** 映射是否仍有效 */
        bool isOpen() const override;

        /** 解除映射并删除共享内存与信号量对象 */
        void close() override;

        /** 非阻塞两段式散聚写入回复槽位（包头 + 负载直写共享内存） */
        bool sendBinaryParts(const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen) override;

      private:
        using FSharedMemory = shm::NativeLayout;

        /** 跨进程请求唤醒信号量名称（<mappingName>.r） */
        std::string m_semName;

        /** 跨进程回复唤醒信号量名称（<mappingName>.w） */
        std::string m_replySemName;

        /** shm_open 返回的文件描述符 */
        int m_fd;

        /** POSIX 命名请求唤醒信号量句柄 */
        sem_t *m_reqSem;

        /** POSIX 命名回复唤醒信号量句柄 */
        sem_t *m_replySem;

        /** 共享内存映射首地址（原子指针支持无锁读取状态） */
        std::atomic<FSharedMemory *> m_memory;
    };
} // namespace rapidlink

#endif

#endif
