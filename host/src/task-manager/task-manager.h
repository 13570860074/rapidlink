#ifndef FTASKMANAGER_H
#define FTASKMANAGER_H

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>
#include "FObjectPool.h"
#include "runtime-sdk.h"
#include "envelope.h"
#include "task-event-service.h"
#include "task-wait-list.h"
#include "task-stream-service.h"

namespace runtime
{

    /** 宿主侧任务调度管理器：统一负责跨线程入站队列收敛、偶数 ID 分配、等待表匹配与三态发包 */
    class FTaskManager
    {
    public:
        FTaskManager();
        ~FTaskManager();

        FTaskManager(const FTaskManager &) = delete;
        FTaskManager &operator=(const FTaskManager &) = delete;

        /** 记录初始化主线程与当前协议版本 */
        void onInit();

    private:
        /** 入站消息包装 */
        struct FEnvelopeWrap
        {
            uint32_t clientId = 0U;
            envelope_t envelope{};
            std::vector<uint8_t> payload;
        };

        /** 新打开的脚本连接项 */
        struct FOpenScript
        {
            uint32_t clientId = 0U;
            uint32_t envelopeVersion = 0U;
        };

        /** 同步等待上下文（栈上分配，仅主线程访问） */
        struct FSyncContext
        {
            bool done = false;
            bool ok = false;
            envelope_t **outReply = NULL;
        };

    private:
        /** 流服务 */
        FTaskStreamService *m_streamService;

        /** 事件服务 */
        FTaskEventService *m_eventService;

        /** 打开/关闭连接队列锁 */
        std::mutex m_globalMutex;

        /** 宿主端任务/流/帧序号偶数 ID 分配器（仅主线程访问，无锁） */
        uint64_t m_taskId;

        /** 等待表内部递增令牌（仅主线程访问，不占用业务偶数任务 ID） */
        uint64_t m_nextWaitToken;

        /** 当前协议版本 */
        uint32_t m_envelopeVersion;

        /** 初始线程 id */
        std::thread::id m_initThreadId;

        /** 生命周期哨兵（防止回调内同步调用 runtime_destroy 后继续访问已释放对象） */
        std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);

        /** 脚本对应的信封版本（仅主线程读写，无锁） */
        std::unordered_map<uint32_t, uint32_t> m_scriptEnvelopeVersions;
        uint32_t m_cachedVersionClientId = 0U;
        uint32_t m_cachedNegotiatedVersion = 0U;

        /** 断开与打开的脚本队列 */
        std::atomic<bool> m_bClosedScript;
        std::vector<uint32_t> m_closedScripts;
        std::atomic<bool> m_bOpenScript;
        std::vector<FOpenScript> m_openScripts;

        /** 接收到的消息队列 */
        std::mutex m_recvEnvelopeMutex;
        std::atomic<bool> m_bRecvEnvelopeWrap;
        std::deque<FEnvelopeWrap *> m_recvEnvelopeWraps;
        FObjectPool<FEnvelopeWrap> m_wrapPool;

        /** 待回复等待表（同步等待与异步回调共用，仅主线程访问，无锁） */
        FTaskWaitList m_waitTasks;
        std::atomic<uint32_t> m_waitSyncCount;

        /** 同步等待按需唤醒条件变量（替代 500us 盲休眠轮询） */
        std::mutex m_syncWakeMutex;
        std::condition_variable m_syncWakeCv;
        std::atomic<uint64_t> m_syncWakeEpoch{0ULL};

        /** 同步等待内部回复回调 */
        static void RUNTIME_SDK_CALL onSyncReply(void *userData, uint32_t clientId, const envelope_t *envelope);

        /** 主线程平台派发回调 */
        static void onPlatformTaskDispatch(void *pointer);

        /** 连接层事件桥接回调 */
        static void onConnectOpenEvent(void *userData, uint32_t clientId, uint32_t envelopeVersion);
        static void onConnectCloseEvent(void *userData, uint32_t clientId);
        static void onConnectRecvMsgEvent(void *userData, uint32_t clientId, const uint8_t *data, uint32_t len);

    private:
        /** 客户端已完成握手上线 */
        void handleClientOpened(uint32_t clientId, uint32_t clientEnvelopeVersion);

        /** 客户端连接已断开 */
        void handleClientClosed(uint32_t clientId);

        /** 收到客户端完整二进制信封（可从后台线程或主线程调用） */
        void handleRecvMessage(uint32_t clientId, const uint8_t *data, uint32_t len);

        /** 在主线程执行任务队列（返回本次是否消费了任意事件） */
        bool implement();

        /** 按消息类型互斥路由单帧已解码信封 */
        void implement(uint32_t clientId, envelope_t *envelope);

        /** 同步阻塞等待直到完成 */
        bool sync(FSyncContext &ctx);

        /** 发送数据 */
        bool send(uint32_t clientId, uint32_t version, envelope_t envelope);

        /** 断开时丢弃该连接全部排队帧，取消时仅丢弃匹配的排队回复 */
        void discardQueuedFrames(uint32_t clientId, uint64_t taskId = 0ULL, uint64_t seq = 0ULL);

        /** 获得约定的信封版本 */
        uint32_t envelopeVersion(uint32_t clientId);

        /** 触发主线程任务处理通知（同步等待中唤醒条件变量，否则投递主线程派发器） */
        void notifyMainThreadWork();

    public:
        /** 获取流服务 */
        FTaskStreamService *streamService();

        /** 获取事件服务 */
        FTaskEventService *eventService();

        /** 当前是否处于主线程 */
        bool isMainThread() const;

        /** 在主线程消费一轮挂起的连接、断开与入站任务队列（返回是否有活动） */
        bool flush() { return this->implement(); }

        /** 当前是否正在主线程阻塞等待同步回复 */
        bool isInSyncWait() const { return this->m_waitSyncCount.load(std::memory_order_acquire) > 0U; }

        /** 跨线程唤醒正处于 sync() 等待中的主线程 */
        void notifySyncWaiters();

        /** 下一个偶数任务/流 id */
        uint64_t nextId();

        /** 单向发送一帧信封 */
        bool send(uint32_t clientId, const envelope_t &envelope);

        /** 同步发送一帧信封并在主线程等待回复 */
        bool sendSync(uint32_t clientId, const envelope_t &envelope, envelope_t **outReply = NULL);

        /** 异步发送一帧信封并可选注册单次回调 */
        bool sendAsync(uint32_t clientId, const envelope_t &envelope, runtime_task_callback_t callback, void *userData, uint64_t *waitToken = NULL);
    };
} // namespace runtime

#endif
