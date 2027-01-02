#ifndef FTASKMANAGER_H
#define FTASKMANAGER_H

#include <atomic>
#include <condition_variable>
#include <deque>
#include <list>
#include <mutex>
#include <map>
#include <thread>
#include <unordered_map>
#include <vector>
#include "FObjectPool.h"
#include "protocol/wire-limits.h"
#include "task/connection-record.h"
#include "protocol/runtime-types.h"
#include "envelope.h"
#include "task-event-service.h"
#include "task-call-stack.h"
#include "task-replies.h"
#include "task-stream-service.h"

namespace rapidlink
{

    /**
     * Host 和 Client 共用的任务调度器。主线程指调用初始化接口、负责派发业务的线程。
     * 连接层可从后台线程入队，只有主线程可以操作连接表、同步栈和异步回复表。
     */
    class FTaskManager
    {
      public:
        FTaskManager();
        ~FTaskManager();

        FTaskManager(const FTaskManager &) = delete;
        FTaskManager &operator=(const FTaskManager &) = delete;

        /** 记录主线程并订阅连接事件 */
        void onInit();

      private:
        /** 由各端的派发实现接入连接事件。同步等待循环也由同一端提供。 */
        void attachTransport();

        /** 入站消息包装 */
        struct FEnvelopeWrap
        {
            uint32_t clientId = 0U;
            /** 收到帧时本端的调用代次。早于某层的请求不能重入该层。 */
            uint64_t generation = 0ULL;
            /** 主线程首次取帧时分配。再次延期仍保留原顺序。 */
            uint64_t order = 0ULL;
            envelope_t envelope{};
            std::vector<uint8_t> payload;
        };

        using FSyncContext = FTaskCallStack::FLevel;

        FTaskStreamService m_streamService;

        FTaskEventService m_eventService;

        /** 任务 ID、流 ID 和帧序号共用计数器，步长为 2，保留本端的奇偶性。 */
        uint64_t m_taskId;

        /** 所属线程 ID */
        std::thread::id m_initThreadId;

        /** 主线程收到销毁请求后停止派发，实际释放由运行时推迟至最外层调用返回。 */
        bool m_stopping = false;

        /** 仅主线程访问。断连时保留身份供 onClose 查询，closing 期间禁止发送。 */
        std::unordered_map<uint32_t, FClientRecord> m_clients;
        struct FCachedClient
        {
            uint32_t clientId = 0U;
            uint32_t envelopeProtoVersion = 0U;
            bool syncFlag = false;
        };
        mutable FCachedClient m_cachedClient;

        /** 按连接、任务和序号保存入站调用链，常用同步请求走栈内 8 槽内联表，异步或溢出退回 map。 */
        static const size_t kInlineInboundSlots = 8U;
        struct FInlineInboundEntry
        {
            FReplyKey key;
            uint64_t causalityId;
        };
        FInlineInboundEntry m_inlineInbound[kInlineInboundSlots];
        size_t m_inlineInboundCount = 0U;
        std::map<FReplyKey, uint64_t> m_pendingInboundReplies;

        // 标志供轮询线程快速跳过空队列，容器本身仍在锁内读写。
        std::mutex m_connectionMutex;
        std::atomic<bool> m_hasPendingCloses;
        std::vector<uint32_t> m_pendingCloses;
        std::atomic<bool> m_hasPendingOpens;
        std::deque<FClientRecord> m_pendingOpens;

        /** 接收队列和延期队列共用一把锁，取消帧可能同时清理两个队列。 */
        std::mutex m_recvEnvelopeMutex;
        std::atomic<bool> m_hasInboundFrames;
        std::deque<FEnvelopeWrap *> m_inboundFrames;
        /** 延期的业务帧和提前到达的回复保留原有顺序。 */
        std::deque<FEnvelopeWrap *> m_deferred;
        uint64_t m_inboundOrder = 0ULL;
        /** 仅由主线程维护。后台取消可能清空队列，出队前仍需加锁复查。 */
        bool m_hasDeferred = false;
        FObjectPool<FEnvelopeWrap> m_wrapPool;

        /** 主线程独占。只有业务处理器的直接同步调用继承入站调用链。 */
        uint64_t m_lastCausalityId;
        /** 当前业务处理器可以传给同步子调用的标识，进入等待循环时暂时清零。 */
        uint64_t m_dispatchCausalityId = 0ULL;
        /** 为独立调用分配非零标识，任务 ID 和帧序号由另一套计数器分配。 */
        uint64_t nextCausalityId();
        /** 保存并恢复上层派发上下文，覆盖嵌套调用和提前返回。 */
        struct FCausalityScope
        {
            uint64_t &current;
            uint64_t previous;
            FCausalityScope(uint64_t &slot, uint64_t value) : current(slot), previous(slot) { current = value; }
            ~FCausalityScope() { current = previous; }
        };

        /** 仅主线程访问。栈上的各层由对应的 sendSync 调用持有。 */
        FTaskCallStack m_syncCalls;
        /** 记录仍可接收回复的异步调用，已匹配的完成通知转由 m_asyncWork 持有。 */
        FAsyncReplies m_asyncReplies;
        /** 主线程持有。延期发送、完成通知和断连收尾共用一个 FIFO。 */
        struct FAsyncWork
        {
            uint32_t clientId;
            /** queued 为 true 表示待发送，为 false 表示待交付的完成通知。断连项单独处理。 */
            FAsyncReplies::FWait wait{};
            /** 断连收尾占据自己的队列位置，保证失败回调可以查询连接身份。 */
            bool close = false;
            envelope_t frame{};
            /** 延期期间由队列节点持有载荷，frame.payload 指向这份副本。 */
            std::vector<uint8_t> payload;

            explicit FAsyncWork(uint32_t client) : clientId(client), close(true) {}
            FAsyncWork(uint32_t clientId, const FAsyncReplies::FWait &wait, const envelope_t *frame);
        };
        std::list<FAsyncWork> m_asyncWork;
        /** 业务回调内即使本端没有同步等待，对端也可能正在等待当前回调返回。 */
        unsigned m_dispatchDepth = 0;
        /** 回调退出时自动恢复派发深度，避免异常或中途返回让后续请求一直延期。 */
        struct FDispatchScope
        {
            unsigned &depth;
            explicit FDispatchScope(unsigned &value) : depth(value) { ++depth; }
            ~FDispatchScope() { --depth; }
        };
        /** 接收时快照当前代次，用来排除请求发送前就已到达的旧帧。 */
        std::atomic<uint64_t> m_callGeneration{0ULL};
        /** 新同步层建立前短暂收集旧帧，只入队，避免在建立边界时进入用户代码。 */
        bool m_collecting = false;

        /** 后台线程只需判断是否唤醒同步等待，嵌套深度由主线程的同步栈维护。 */
        std::atomic_bool m_inSyncWait{false};

        /** Host 在空闲时等待条件变量，Client 的同步循环主动轮询连接。 */
        std::mutex m_syncWakeMutex;
        std::condition_variable m_syncWakeCv;
        /** 每次唤醒递增，覆盖最后一次检查队列到实际进入等待之间的通知。 */
        std::atomic<uint64_t> m_syncWakeEpoch{0ULL};

        /** 主线程平台派发回调 */
        static void onPlatformTaskDispatch(void *pointer);

        /** 连接层事件桥接回调 */
        static void onConnectOpenEvent(void *userData, const FClientRecord *record);
        static void onConnectCloseEvent(void *userData, uint32_t clientId);
        static void onConnectRecvMsgEvent(void *userData, uint32_t clientId, const uint8_t *data, uint32_t len);

        /** 连接层只提交状态变化，用户回调在主线程排空队列时执行。 */
        void enqueueOpen(const FClientRecord &record);
        void enqueueClose(uint32_t clientId);

        /** 收到对端的完整信封，可从后台线程或主线程调用。 */
        void handleRecvMessage(uint32_t clientId, const uint8_t *data, uint32_t len);

        /** 只检查入站工作。异步回调和延期帧需等当前同步层允许派发。 */
        bool hasPendingInbound() const
        {
            return m_hasInboundFrames.load(std::memory_order_acquire) ||
                   m_hasPendingOpens.load(std::memory_order_acquire) ||
                   m_hasPendingCloses.load(std::memory_order_acquire);
        }

        bool drainQueues();

        /** 尝试在当前调用层派发，返回 false 时由调用方保留帧。 */
        bool tryDispatch(uint32_t clientId, const envelope_t *envelope, uint64_t generation, uint64_t order);

        /** 按首次派发顺序插入延期队列，调用方持有 m_recvEnvelopeMutex。 */
        void deferInbound(FEnvelopeWrap *wrap);

        /** 派发已获准执行的业务请求、流帧或事件。 */
        void dispatchBusiness(uint32_t clientId, const envelope_t *envelope);

        /** 子层退出后恢复父层在提前回复之前收到的业务。 */
        void resumeInbound();
        /** 标记匹配的同步层失败，撤销未发送帧并结算对应的异步等待。 */
        bool cancelCalls(uint32_t clientId, uint64_t id = 0ULL, uint64_t seq = 0ULL);
        /** 保存延期工作所需的帧副本，调用方返回后可以释放原载荷。 */
        void queueAsync(uint32_t clientId, const FAsyncReplies::FWait &wait, const envelope_t *frame);
        /** 等待表已移除对应项，按当前派发状态选择直接回调或延期交付。 */
        void completeAsync(uint32_t clientId, const FAsyncReplies::FWait &wait, const envelope_t *reply);
        /** 按提交顺序处理本轮异步工作，回调中新建的工作留待下一轮。 */
        bool drainAsync();
        /** 将已受理的请求交给通道，若发送失败则通过完成路径通知业务层。 */
        void sendQueued(FAsyncWork &work);
        /** 先发送同一连接、同一流或订阅上积压的前序帧，防止后续帧越序。 */
        void sendPrecedingFrames(uint32_t clientId, const envelope_t &frame);

        /** 退出实际阻塞的同步等待，恢复线程唤醒机制。 */
        void leaveSync();

        /** 同步阻塞等待直到完成 */
        bool sync(FSyncContext &ctx);

        /** 发送数据 */
        bool send(uint32_t clientId, uint32_t version, envelope_t envelope);

        /** 断开时清空连接队列，取消时只丢弃同版本、同任务的匹配帧。 */
        void discardQueuedFrames(uint32_t clientId, const envelope_t *cancel = nullptr, bool deferredOnly = false);

        /** 归还入站包装对象至对象池（超过 64 KiB 的载荷缓冲释放底层内存避免常驻峰值） */
        void releaseEnvelopeWrap(FEnvelopeWrap *wrap);

        /** 回复或取消时消费一次入站资格。取消整条流或断连时批量移除。 */
        void addPendingInbound(const FReplyKey &key, uint64_t causalityId);
        bool hasPendingInboundKey(const FReplyKey &key) const;
        bool peekPendingInbound(const FReplyKey &key, uint64_t &outCausalityId) const;
        bool consumePendingInbound(const FReplyKey &key, uint64_t &outCausalityId);
        bool takePendingInbound(uint32_t clientId, uint64_t id, uint64_t seq, bool allSeq = false);

        /** 获得约定的信封版本与活跃连接信息（带单客户端内联缓存） */
        bool lookupActiveClient(uint32_t clientId, uint32_t &outVersion, bool &outSyncFlag) const;
        uint32_t envelopeVersion(uint32_t clientId) const;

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
        bool flush() { return this->drainQueues(); }

        /** 当前是否正在主线程阻塞等待同步回复 */
        bool isInSyncWait() const { return this->m_inSyncWait.load(std::memory_order_acquire); }

        /** 跨线程唤醒正在同步等待的主线程 */
        void notifySyncWaiters();

        /** 延迟销毁准备：标记失效、唤醒同步等待并结算全部未决等待回调 */
        void prepareDestroy();

        /** 查询连接快照，onOpen 和 onClose 回调内均有效。 */
        bool clientInfo(uint32_t clientId, FClientRecord &outRecord) const;

        /** 枚举已握手且尚未进入关闭流程的连接。 */
        std::vector<FClientRecord> listClients() const;

        /** 单次完成回复入站 EXPECT_REPLY 请求/流/事件（已回执或不存在时返回 false） */
        bool replyInbound(uint32_t clientId, const envelope_t &envelope);

        /** 分配本端的下一个任务、流或帧序号。 */
        uint64_t nextId();

        /** 单向发送一帧信封 */
        bool send(uint32_t clientId, const envelope_t &envelope);

        /** 同步发送一帧信封并在主线程等待回复 */
        bool sendSync(uint32_t clientId, const envelope_t &envelope, runtime_reply_buffer_t *output);

        /** 流和事件沿用独立回复的所有权约定，与普通任务共用同步等待和回复写入逻辑。 */
        bool sendSync(uint32_t clientId, const envelope_t &envelope, runtime_envelope_t **outReply);

        /** 异步发送一帧信封并可选注册单次回调 */
        bool sendAsync(uint32_t clientId, const envelope_t &envelope, runtime_task_callback_t callback, void *userData);
    };
} // namespace rapidlink

#endif
