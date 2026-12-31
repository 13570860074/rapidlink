#ifndef RAPIDLINK_CLIENT_WINDOWS_SHARED_MEMORY_CLIENT_H
#define RAPIDLINK_CLIENT_WINDOWS_SHARED_MEMORY_CLIENT_H

#ifdef _WIN32

#include "shared-memory-client.h"
#include "shared-memory/native-layout.h"
#include <atomic>
#include <windows.h>

/** Windows 共享内存客户端（支持命名 Event 按需唤醒服务端） */
class WindowsSharedMemoryClient : public SharedMemoryClient
{
  public:
    WindowsSharedMemoryClient();
    ~WindowsSharedMemoryClient() override;

    WindowsSharedMemoryClient(const WindowsSharedMemoryClient &) = delete;
    WindowsSharedMemoryClient &operator=(const WindowsSharedMemoryClient &) = delete;

    /** 按握手名称打开既有 Windows 文件映射及唤醒事件 */
    bool open(const std::string &channelName) override;

    /** 解除映射并关闭内核句柄 */
    void close() override;

    /** 无锁判断映射是否有效 */
    bool isOpen() const override;

    /** 无锁检查回复槽位是否有待读取数据 */
    bool hasReadableData() const override;

    /** 设置客户端休眠门控位（Interlocked 全屏障防丢失唤醒） */
    void setReplyWaiting(bool waiting) override;

    /** 阻塞等待服务端跨进程 Event 唤醒 */
    bool waitForReply() override;

    /** 主动触发 Event 唤醒等待线程（用于关闭退出） */
    void wakeReplyWaiter() override;

    /** 非阻塞向请求槽位写入单个分片；若服务端处于休眠门控态则触发 SetEvent */
    bool sendBinaryMsg(const uint8_t *data, uint32_t len, const uint8_t *payload = nullptr, uint32_t size = 0) override;

    /** 非阻塞读取回复槽位并立即归还槽位 */
    bool pollOne(std::vector<uint8_t> &chunk) override;

    /** 非阻塞窥视回复槽只读视图（无拷贝） */
    bool peekReplySlot(const uint8_t *&data, uint32_t &len) override;

    /** 归还当前回复槽位 */
    void releaseReplySlot() override;

  private:
    using SharedMemory = rapidlink::shm::NativeLayout;

    /** Win32 文件映射内核句柄 */
    HANDLE m_mapping;

    /** 服务端创建的跨进程请求唤醒事件句柄（<channelName>.r） */
    HANDLE m_reqEvent;

    /** 服务端创建的跨进程回复唤醒事件句柄（<channelName>.w） */
    HANDLE m_replyEvent;

    /** MapViewOfFile 映射首地址（原子指针支持无锁状态检查） */
    std::atomic<SharedMemory *> m_memory;
};

#endif

#endif
