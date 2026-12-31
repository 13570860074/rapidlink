#ifndef RAPIDLINK_CLIENT_HOST_FAST_CHANNEL_H
#define RAPIDLINK_CLIENT_HOST_FAST_CHANNEL_H

#include "connect-manager/connection-types.h"
#include "connect-manager/shared-memory/shared-memory-transport.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

/**
 * Host 客户端共享内存加速通道管理器（对标 runtime 侧 FHostFastChannel）。
 *
 * 职责：
 * 1. 管理各客户端的共享内存映射与 Opening -> Active 握手状态；
 * 2. 提供 trySend() 统一业务发送路由（未激活返回 Inactive 交由调用方回退 WS）；
 * 3. 在主线程 poll() 中驱动握手核对、超时回退与业务消息批量收割，并通过全局 EventManager 分发事件。
 */
class HostFastChannel : public std::enable_shared_from_this<HostFastChannel>
{
  public:
    /** 发送结果（与 runtime 的 FHostFastChannel::SendResult 保持一致） */
    enum class SendResult
    {
        /** 通道未激活，调用方可回退 WebSocket 发送 */
        Inactive,
        /** 已通过共享内存完整发送 */
        Sent,
        /** 通道处于升级中或发送失败/超时 */
        Failed
    };

    /** 通知连接服务握手就绪、升级失败或活动通道故障 */
    struct Callbacks
    {
        void *userData = nullptr;
        void (*onReady)(void *userData, uint32_t clientId) = nullptr;
        void (*onFallback)(void *userData, uint32_t clientId) = nullptr;
    };

    explicit HostFastChannel(const ConnectionDispatch &dispatch);
    ~HostFastChannel();

    HostFastChannel(const HostFastChannel &) = delete;
    HostFastChannel &operator=(const HostFastChannel &) = delete;

    /** 设置所属连接服务的通道状态回调 */
    void setCallbacks(const Callbacks &callbacks);

    /** 标记指定客户端进入升级等待（已发出 CreateHostFastChannelTask，尚未收到回复） */
    void beginOpening(uint32_t clientId, std::chrono::steady_clock::time_point deadline);

    /** 收到服务端回复后打开共享内存映射，等待 poll() 完成握手名称核对 */
    bool open(uint32_t clientId, const std::string &channelName, uint32_t envelopeVersion);

    /** 判断指定客户端是否处于升级等待中 */
    bool isOpening(uint32_t clientId) const;

    /** 任意线程调用：WebSocket 断开时立即中止该客户端阻塞中的共享内存发送 */
    void abortSends(uint32_t clientId);

    /** 关闭并移除指定客户端的共享内存通道 */
    void close(uint32_t clientId);

    /** 关闭并清空全部客户端的共享内存通道 */
    void closeAll();

    /** 尝试通过加速通道发送业务消息 */
    SendResult trySend(uint32_t clientId, const uint8_t *data, uint32_t len, const uint8_t *payload = nullptr,
                       uint32_t size = 0);

    /** 驱动所有通道的握手核对、超时检查和业务回复批量收割；返回本次处理的业务消息条数 */
    size_t poll(size_t maxEvents, DirectMessageFn tryDirect = nullptr, void *userData = nullptr);

    /** 主线程进入同步等待前关闭客户端休眠门控，避免服务端热路径触发多余跨进程唤醒 */
    void beginSyncWait();

    /** 主线程退出同步等待后恢复客户端休眠门控（Dekker 复查，若已有新数据立即补发调度） */
    void endSyncWait();

    /** 判断主线程是否正处于加速通道突发派发循环中 */
    bool isDispatching() const { return this->m_dispatchDepth > 0U; }

  private:
    /** 收到消息后的主线程突发续期自旋窗口（微秒，与 runtime 侧 FHostFastChannel 对称） */
    static constexpr uint32_t kBurstContinueWindowUs = 200U;

    /** 单个客户端加速通道状态 */
    enum class State
    {
        /** 等待服务端回复或映射握手核对 */
        Opening,
        /** 握手完成，业务数据面已切换到共享内存 */
        Active
    };

    /** 单个客户端加速通道上下文 */
    struct Channel
    {
        State state = State::Opening;
        std::string channelName;
        std::chrono::steady_clock::time_point deadline;
        std::unique_ptr<SharedMemoryTransport> transport;
        std::shared_ptr<std::atomic_bool> sendAbort;
        std::unique_ptr<std::atomic_bool> stopWake;
        std::thread wakeThread;
    };

    /** 主线程调度轮询入口 */
    static void onPollDispatch(void *userData);

    /** 主线程同步突发结束后的延迟休眠门控恢复入口 */
    static void onSyncReArmDispatch(void *userData);

    /** 向主线程投递一次加速通道轮询任务 */
    void schedulePoll();

    /** 向主线程投递一次延迟恢复休眠门控任务（同步突发期间保持 replyWaiting=0，退回事件循环后再恢复） */
    void scheduleSyncReArm();

    /** 同步突发退出到事件循环后恢复休眠门控并执行 Dekker 复查 */
    void reArmAfterSyncBurst();

    /** 主线程事件收割与突发续期轮询主循环（对标 runtime 侧 onPollDispatch） */
    void runDispatchLoop();

    /** 批量设置所有通道的客户端休眠门控位；waiting=true 时执行 Dekker 复查并返回是否存在漏网可读槽位 */
    bool setChannelsReplyWaiting(bool waiting);

    /** 启动跨进程回复唤醒监听线程（空闲时阻塞在内核信号量/Event，0% CPU） */
    void startWakeThread(Channel &channel);

    /** 安全停止并回收通道的跨进程唤醒监听线程 */
    void stopWakeThread(Channel &channel);

    /** 驱动 Opening 阶段通道的握手与超时检查 */
    void pollOpening(uint32_t clientId, Channel &channel);

    /** 在 maxEvents 预算内收割 Active 通道的业务消息 */
    void pollActive(uint32_t clientId, size_t &handled, size_t maxEvents, DirectMessageFn tryDirect, void *userData);

    /** 刷新单通道热路径缓存 */
    void refreshSingleChannelCache();

    /** 唤醒线程也读取调度回调，不随主线程的通道状态回调一起重置。 */
    const ConnectionDispatch m_dispatch;

    /** 所属连接服务回调 */
    Callbacks m_callbacks;

    /** 按客户端 ID 保存加速通道 */
    std::map<uint32_t, Channel> m_channels;

    /** 单通道直达缓存（99% 场景仅 1 个通道，避免每帧 std::map::find） */
    uint32_t m_singleClientId = 0U;
    Channel *m_singleChannel = nullptr;

    /** 当前主线程 onPollDispatch 嵌套深度（>0 时跳过外层突发循环并推迟恢复休眠门控） */
    uint32_t m_dispatchDepth = 0U;

    /** 当前通道休眠门控位是否处于已武装（replyWaiting=1）状态，同步突发期间保持 false 消除逐次 SEQ_CST 栅栏 */
    bool m_replyWaitingArmed = true;

    /** 是否已向主线程事件循环投递过同步突发结束后的延迟恢复任务 */
    bool m_syncReArmScheduled = false;

    /** 复用的轮询客户端 ID 快照缓冲，避免自旋轮询反复堆分配 */
    std::vector<uint32_t> m_pollClientIds;

    /** 复用的单条接收消息缓冲，避免逐包重新分配 */
    std::vector<uint8_t> m_receivedPacket;

    /** 跨线程断开中止标志表（WS 线程调用 abortSends() 时仅加此锁置位） */
    std::mutex m_abortMutex;
    std::map<uint32_t, std::shared_ptr<std::atomic_bool>> m_abortFlags;
};

#endif
