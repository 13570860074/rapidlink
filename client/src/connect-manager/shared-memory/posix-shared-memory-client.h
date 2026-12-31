#ifndef RAPIDLINK_CLIENT_POSIX_SHARED_MEMORY_CLIENT_H
#define RAPIDLINK_CLIENT_POSIX_SHARED_MEMORY_CLIENT_H

#if defined(__APPLE__) || defined(__linux__)

#include "shared-memory-client.h"
#include "shared-memory/native-layout.h"
#include <atomic>
#include <semaphore.h>

/** macOS / Linux 共用的 POSIX 共享内存客户端（支持命名信号量按需唤醒服务端） */
class PosixSharedMemoryClient : public SharedMemoryClient
{
  public:
    PosixSharedMemoryClient();
    ~PosixSharedMemoryClient() override;

    PosixSharedMemoryClient(const PosixSharedMemoryClient &) = delete;
    PosixSharedMemoryClient &operator=(const PosixSharedMemoryClient &) = delete;

    /** 按握手名称打开既有 POSIX 共享内存映射及唤醒信号量 */
    bool open(const std::string &channelName) override;

    /** 解除映射并关闭文件描述符与信号量 */
    void close() override;

    /** 无锁判断映射是否有效 */
    bool isOpen() const override;

    /** 无锁检查回复槽位是否有待读取数据 */
    bool hasReadableData() const override;

    /** 设置客户端休眠门控位（SEQ_CST 屏障防丢失唤醒） */
    void setReplyWaiting(bool waiting) override;

    /** 阻塞等待服务端跨进程回复信号量唤醒 */
    bool waitForReply() override;

    /** 主动触发信号量唤醒等待线程（用于关闭退出） */
    void wakeReplyWaiter() override;

    /** 非阻塞向请求槽位写入单个分片；若服务端处于休眠门控态则触发 sem_post */
    bool sendBinaryMsg(const uint8_t *data, uint32_t len, const uint8_t *payload = nullptr, uint32_t size = 0) override;

    /** 非阻塞读取回复槽位并立即归还槽位 */
    bool pollOne(std::vector<uint8_t> &chunk) override;

    /** 非阻塞窥视回复槽只读视图（无拷贝） */
    bool peekReplySlot(const uint8_t *&data, uint32_t &len) override;

    /** 归还当前回复槽位 */
    void releaseReplySlot() override;

  private:
    using SharedMemory = rapidlink::shm::NativeLayout;

    /** shm_open 返回的文件描述符 */
    int m_fd;

    /** 服务端创建的跨进程请求唤醒信号量（<channelName>.r） */
    sem_t *m_reqSem;

    /** 服务端创建的跨进程回复唤醒信号量（<channelName>.w） */
    sem_t *m_replySem;

    /** mmap 映射首地址（原子指针支持无锁状态检查） */
    std::atomic<SharedMemory *> m_memory;
};

#endif

#endif
