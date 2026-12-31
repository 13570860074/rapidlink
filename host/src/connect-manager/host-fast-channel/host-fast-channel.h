#ifndef FHostFastChannel_H
#define FHostFastChannel_H

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "shared-memory/shared-memory-transport.h"

namespace rapidlink
{

    class FHostFastChannel;

    /** 单个脚本连接对应的共享内存加速通道上下文 */
    struct FHostFastChannelClient
    {
        /** 所属加速通道管理服务 */
        FHostFastChannel *service = NULL;

        /** 与 WebSocket 会话一致的客户端 ID */
        unsigned int clientId = 0U;

        /** WebSocket 会话是否仍然有效 */
        std::atomic_bool connected{true};

        /** WS 开启回复发送成功后置为 true，此后业务数据切换走共享内存 */
        std::atomic_bool active{false};

        /** 共享内存传输层（负责单槽排队、大包分片阻塞发送与接收分发） */
        std::unique_ptr<FSharedMemoryTransport> transport;

        /** 跨进程事件唤醒监听线程（空闲时阻塞在内核信号量/Event，0% CPU） */
        std::thread wakeThread;
    };

    /**
     * 宿主与脚本之间的可选共享内存加速通道（Fast Track）。
     *
     * 生命周期由 WebSocket 控制面协商：prepare() 创建映射 -> WS 回复成功 -> activate() 启用；
     * 空闲时阻塞等待内核事件，唤醒主线程后用 200us 自旋窗口连续收发。
     */
    class FHostFastChannel
    {
      public:
        FHostFastChannel();
        ~FHostFastChannel();

        /** 停止监听并释放全部通道 */
        void close();

        /** 为指定客户端创建共享内存映射并写入握手名称；activate() 前仍处于 Pending 状态 */
        bool prepare(unsigned int clientId, uint32_t envelopeVersion, std::string &channelName);

        /** WS 开启回复发送成功后激活通道，允许业务数据走共享内存 */
        bool activate(unsigned int clientId);
        bool isActive(uint32_t id)
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (const auto &item : *m_clients)
                if (item->clientId == id)
                    return item->connected.load() && item->active.load();
            return false;
        }

        /** 标记指定客户端通道失效、立即取消其阻塞发送，并排队到主线程释放映射 */
        void close(unsigned int clientId);

        /** 在主线程处理挂起关闭并执行一轮共享内存收发；有任何收发进展返回 true */
        bool poll();

        /** 主线程进入同步等待前关闭服务端休眠门控，避免客户端回执触发多余跨进程唤醒 */
        void beginSyncWait();

        /** 在任何派发深度下均可短暂休眠。置位后复查槽位，返回 true 表示无需阻塞。 */
        bool setSyncSleeping(bool sleeping) { return setClientsRequestWaiting(sleeping); }

        /** 主线程退出同步等待后恢复服务端休眠门控（Dekker 复查，若已有新数据立即补发调度） */
        void endSyncWait();

        /** 发送结果：Inactive 表示未激活（可回退 WS），Sent 表示成功，Failed 表示发送失败 */
        enum class SendResult
        {
            Inactive,
            Sent,
            Failed
        };

        /** 尝试通过已激活的加速通道两段式直写发送业务消息（包头 + 负载，仅主线程无锁快路径） */
        SendResult trySendParts(unsigned int clientId, const uint8_t *head, uint32_t headLen, const uint8_t *body,
                                uint32_t bodyLen);

      private:
        using Clients = std::vector<std::shared_ptr<FHostFastChannelClient>>;

        /** 收发有进展后的续期探测窗口（微秒） */
        static constexpr uint32_t kBurstContinueWindowUs = 200U;
        /** 每轮普通派发的时间预算。按批检查，不打断正在执行的回调。 */
        static constexpr uint32_t kDispatchBudgetUs = 2000U;

        /** 修改客户端集合前执行写时复制，避免影响重入 poll() 持有的快照 */
        Clients &clientsForUpdate();

        /** 将共享内存收到的完整业务消息直达转发到任务管理器 */
        void handleSharedMemoryMessage(FHostFastChannelClient &client, const uint8_t *data, uint32_t len);

        /** 在主线程中关闭并移除挂起释放的客户端通道 */
        void processPendingCloses();

        /** 批量设置所有活跃客户端的服务端休眠门控位；waiting=true 时同时检查是否有漏网可读数据 */
        bool setClientsRequestWaiting(bool waiting);

        /** 将收包交还给主循环，补派已到达但没有触发唤醒的请求。 */
        void resumeRequestNotifications();

        /** 刷新单客户端主线程直达缓存（调用方需持有 m_mutex 且处于主线程） */
        void refreshSingleClientCacheLocked();

        /** 主线程处理请求到达、回复槽可写和连接关闭通知（有任务时自动进入 200us 细粒度续期轮询） */
        static void onPollDispatch(void *parameter);

        /** 底层共享内存强类型接收回调 */
        static void onRecvBinaryMsg(void *userData, const uint8_t *data, uint32_t len);

      private:
        /** 保护客户端集合与挂起关闭列表 */
        std::mutex m_mutex;

        /** 初始化所在主线程 ID，用于主线程单客户端无锁快路径 */
        std::thread::id m_mainThreadId;

        /** 单客户端直达缓存（仅在主线程维护与访问，m_clients->size() == 1 时非空，生命周期由 m_clients 与 m_pollDepth
         * 保证） */
        FHostFastChannelClient *m_singleClient = nullptr;

        /** 当前主线程 poll() 嵌套深度（>0 时推迟 processPendingCloses 释放，避免重入同步等待期间释放正在执行的
         * transport）
         */
        uint32_t m_pollDepth = 0U;

        /** 当前主线程 onPollDispatch 嵌套深度（>0 时推迟恢复服务端休眠门控） */
        uint32_t m_pollDispatchDepth = 0U;

        /** 等待主线程释放的客户端 ID 列表 */
        std::vector<uint32_t> m_closeClients;

        /** 当前客户端通道列表，通过 shared_ptr 快照支持 poll() 安全重入 */
        std::shared_ptr<Clients> m_clients = std::make_shared<Clients>();

        /** 无锁标记：是否存在已注册客户端，空载时跳过轮询快照拷贝 */
        std::atomic_bool m_hasClients{false};

        /** 无锁标记：是否存在等待主线程处理的关闭请求 */
        std::atomic_bool m_hasClientChanges{false};

        /** 服务是否正在关闭 */
        std::atomic_bool m_closing;
    };
} // namespace rapidlink

#endif
