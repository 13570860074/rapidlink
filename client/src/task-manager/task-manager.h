#ifndef RAPIDLINK_CLIENT_TASK_MANAGER_H
#define RAPIDLINK_CLIENT_TASK_MANAGER_H

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "envelope.h"
#include "task/task-call-stack.h"

/** Native 任务管理器（主线程收发与同步等待，子线程入站事件排队） */
class TaskManager
{
  public:
    /** 外层回调表 */
    struct FTaskCallbacks
    {
        void *userData = nullptr;
        /** 进入同步等待时，让外层派发已就绪但还在等事件循环的消息。 */
        void (*onSyncEnter)(void *userData) = nullptr;
        /** 握手参数已登记，通知绑定层检查待派发的连接。 */
        void (*onHostRegistered)(void *userData) = nullptr;
        void (*onClose)(void *userData, uint32_t clientId) = nullptr;
        void (*onMessage)(void *userData, uint32_t clientId, const uint8_t *data, uint32_t len) = nullptr;
    };

  public:
    TaskManager() = default;
    ~TaskManager();

    TaskManager(const TaskManager &) = delete;
    TaskManager &operator=(const TaskManager &) = delete;

    void onInit();
    void setCallbacks(const FTaskCallbacks &callbacks);
    bool isMainThread() const;
    bool isWaitingSync() const { return this->m_waitDepth.load() > 0U; }
    /** 仅主线程查询，与 sendFrame 使用相同的连接登记状态。 */
    bool isHostRegistered(uint32_t clientId) const { return this->wireOptions(clientId).version != 0U; }

    /** 在主线程立即派发全部待处理入站事件（供加速通道突发循环零延迟直通消费） */
    void flushPending();
    void flush() { flushPending(); }
    bool isInSyncWait() const { return isWaitingSync(); }

    /** 单向发送一帧已编码信封（仅主线程调用） */
    bool send(uint32_t clientId, const uint8_t *data, uint32_t len);

    /** 同步发送一帧已编码信封并阻塞等待匹配回复帧（仅主线程调用） */
    bool sendSync(uint32_t clientId, const uint8_t *data, uint32_t len, std::vector<uint8_t> &outReply);

    /**
     * 零拷贝目标缓冲版同步发送：回复直接写入 replyBuf（1 次 memcpy，零堆分配）。
     * 返回值：>0 为写入 replyBuf 的字节数；<0 表示回复超过 replyCap，(-返回值) 为总字节数且完整回复已写入
     * overflowOut；0 为失败。
     */
    int32_t sendSyncInto(uint32_t clientId, const uint8_t *data, uint32_t len, uint8_t *replyBuf, uint32_t replyCap,
                         std::vector<uint8_t> &overflowOut);

    /**
     * 预注册缓冲同步发送，核对调用方传入的任务 ID 和协议版本。
     * 返回值语义与 sendSyncInto 一致。
     */
    int32_t sendSyncFast(uint32_t clientId, const uint8_t *data, uint32_t len, uint64_t taskId, uint32_t frameVersion,
                         uint8_t *replyBuf, uint32_t replyCap, std::vector<uint8_t> &overflowOut);

  private:
    enum ETaskEventType
    {
        kHostOpen,
        kHostClose,
        kHostMessage,
    };

    /** 同步等待上下文（栈上分配，仅主线程访问） */
    struct FSyncWait : rapidlink::FTaskCallStack::FLevel
    {
        uint8_t *outBuf = nullptr;
        uint32_t outCap = 0U;
        uint32_t outLen = 0U;
        std::vector<uint8_t> *rawReply = nullptr;
    };

    struct WireOptions
    {
        uint32_t version = 0U;
        bool syncFlag = false;
    };

    /** 主线程待派发事件 */
    struct PendingEvent
    {
        ETaskEventType type = kHostOpen;
        uint32_t clientId = 0U;
        WireOptions wire;
        std::vector<uint8_t> raw;
    };

  private:
    std::thread::id m_initThreadId;
    FTaskCallbacks m_callbacks;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);

    /** 每条连接的握手结果（仅主线程读写，无锁 + 单槽内联缓存） */
    std::unordered_map<uint32_t, WireOptions> m_hosts;
    mutable uint32_t m_cachedClientId = 0U;
    mutable WireOptions m_cachedWire;

    /** 当前主线程同步等待栈（仅主线程访问，无锁） */
    std::atomic<uint32_t> m_waitDepth{0U};
    rapidlink::FTaskCallStack m_syncCalls;

    /** 子线程入站队列 */
    std::mutex m_queueMutex;
    std::atomic_bool m_hasPending{false};
    std::deque<PendingEvent> m_pendingEvents;

  private:
    static void onPlatformTaskDispatch(void *userData);
    static void onHostOpenEvent(void *userData, uint32_t clientId, uint32_t envelopeVersion, bool syncFlag);
    static void onHostCloseEvent(void *userData, uint32_t clientId);
    static void onHostMessageEvent(void *userData, uint32_t clientId, const uint8_t *data, uint32_t len);
    static bool tryConsumeDirectMessage(void *userData, uint32_t clientId, const uint8_t *data, uint32_t len);

    /** 将完整回复帧交付给匹配的同步等待项（直接写入固定缓冲或溢出 vector） */
    static void deliverSyncReply(FSyncWait *wait, const uint8_t *data, uint32_t len);

    /** 直通收包与普通队列共用匹配规则，取消时 seq 为零表示整个任务。 */
    bool consumeSyncReply(uint32_t clientId, const envelope_t &header, const uint8_t *data, uint32_t len);
    bool cancelSyncWaits(uint32_t clientId, uint64_t taskId = 0, uint64_t seq = 0);

    /** 入队并返回队列是否由空变为非空，同一批消息只需唤醒主线程一次。 */
    bool enqueue(PendingEvent event);
    /** 同一主线程的所有重入层共享待派发队列。 */
    void implement();

    /** 在主线程路由单条入站二进制信封 */
    void handleMessage(uint32_t clientId, const uint8_t *data, uint32_t len);

    /** 同步阻塞自旋等待直到 wait 完成 */
    bool sync(FSyncWait &wait);

    /** 已按连接版本编码的帧直接发送，其他可解码帧由目标版本编码器重新编码。 */
    bool sendFrame(uint32_t clientId, const envelope_t &frame, const uint8_t *data, uint32_t len, bool sync);

    /** 三种同步入口共用校验、等待登记、发送以及回复缓冲区处理。 */
    int32_t sendAndWait(uint32_t clientId, const uint8_t *data, uint32_t len, uint8_t *replyBuf, uint32_t replyCap,
                        std::vector<uint8_t> &overflowOut, uint64_t expectedId = 0, uint32_t expectedVersion = 0);

    WireOptions wireOptions(uint32_t clientId) const;
};

#endif
