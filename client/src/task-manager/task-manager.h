#ifndef RAPIDLINK_CLIENT_TASK_MANAGER_H
#define RAPIDLINK_CLIENT_TASK_MANAGER_H

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "FObjectPool.h"
#include "application/manager.h"
#include "envelope.h"

/** Native 任务管理器（主线程收发与同步等待，子线程入站事件排队） */
class TaskManager : public FManager
{
public:
	/** 外层回调表 */
	struct FTaskCallbacks
	{
		void *userData = nullptr;
		void (*onClose)(void *userData, uint32_t clientId) = nullptr;
		void (*onMessage)(void *userData, uint32_t clientId, const uint8_t *data, uint32_t len) = nullptr;
	};

public:
	TaskManager();
	~TaskManager();

	TaskManager(const TaskManager &) = delete;
	TaskManager &operator=(const TaskManager &) = delete;

	void onInit() override;
	void setCallbacks(const FTaskCallbacks &callbacks);
	bool isMainThread() const;
	bool isWaitingSync() const { return this->m_waitDepth.load() > 0U; }

	/** 在主线程立即派发全部待处理入站事件（供加速通道突发循环零延迟直通消费） */
	void flushPending();

	/** 单向发送一帧已编码信封（仅主线程调用） */
	bool send(uint32_t clientId, const uint8_t *data, uint32_t len);

	/** 同步发送一帧已编码信封并阻塞等待匹配回复帧（仅主线程调用） */
	bool sendSync(uint32_t clientId, const uint8_t *data, uint32_t len, std::vector<uint8_t> &outReply);

	/**
	 * 零拷贝目标缓冲版同步发送：回复直接写入 replyBuf（1 次 memcpy，零堆分配）。
	 * 返回值：>0 为写入 replyBuf 的字节数；<0 表示回复超过 replyCap，(-返回值) 为总字节数且完整回复已写入 overflowOut；0 为失败。
	 */
	int32_t sendSyncInto(uint32_t clientId, const uint8_t *data, uint32_t len,
						 uint8_t *replyBuf, uint32_t replyCap, std::vector<uint8_t> &overflowOut);

	/**
	 * 极速预注册缓冲同步发送：由调用方直接传入已写入信封头的 taskId 与 frameVersion，跳过 C++ 侧重复 envelope_decode。
	 * 返回值语义与 sendSyncInto 一致。
	 */
	int32_t sendSyncFast(uint32_t clientId, const uint8_t *data, uint32_t len,
						 uint64_t taskId, uint32_t frameVersion,
						 uint8_t *replyBuf, uint32_t replyCap, std::vector<uint8_t> &overflowOut);

private:
	enum ETaskEventType
	{
		kHostOpen,
		kHostClose,
		kHostMessage,
	};

	/** 同步等待上下文（栈上分配，仅主线程访问） */
	struct FSyncWait
	{
		uint32_t clientId = 0U;
		uint64_t taskId = 0ULL;
		uint64_t seq = 0ULL;
		bool done = false;
		bool ok = false;
		uint8_t *outBuf = nullptr;
		uint32_t outCap = 0U;
		uint32_t outLen = 0U;
		std::vector<uint8_t> *outReply = nullptr;
	};

	/** 主线程待派发事件 */
	struct PendingEvent
	{
		ETaskEventType type = kHostOpen;
		uint32_t clientId = 0U;
		uint32_t envelopeVersion = 0U;
		std::vector<uint8_t> raw;
	};

private:
	std::thread::id m_initThreadId;
	FTaskCallbacks m_callbacks;
	uint32_t m_envelopeVersion = 0U;
	std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);

	/** 宿主对应的信封版本（仅主线程读写，无锁 + 单槽内联缓存） */
	std::unordered_map<uint32_t, uint32_t> m_hostEnvelopeVersions;
	mutable uint32_t m_cachedVersionClientId = 0U;
	mutable uint32_t m_cachedNegotiatedVersion = 0U;

	/** 当前主线程同步等待栈（仅主线程访问，无锁） */
	std::atomic<uint32_t> m_waitDepth{0U};
	std::vector<FSyncWait *> m_syncWaits;

	/** 版本覆写时的可复用发送缓冲区（仅主线程访问，无锁） */
	std::vector<uint8_t> m_sendBytes;

	/** 子线程入站队列 */
	std::mutex m_queueMutex;
	std::atomic_bool m_hasPending{false};
	std::vector<PendingEvent *> m_pendingEvents;
	FObjectPool<PendingEvent> m_eventPool;

private:
	static void onPlatformTaskDispatch(void *userData);
	static void onHostOpenEvent(void *userData, uint32_t clientId, uint32_t envelopeVersion);
	static void onHostCloseEvent(void *userData, uint32_t clientId);
	static void onHostMessageEvent(void *userData, uint32_t clientId, const uint8_t *data, uint32_t len);
	static bool tryConsumeDirectMessage(void *userData, uint32_t clientId, const uint8_t *data, uint32_t len);

	/** 将完整回复帧交付给匹配的同步等待项（直接写入固定缓冲或溢出 vector） */
	static void deliverSyncReply(FSyncWait *wait, const uint8_t *data, uint32_t len);

	/** 在主线程消费全部待派发事件 */
	void implement();

	/** 在主线程路由单条入站二进制信封 */
	void handleMessage(uint32_t clientId, const uint8_t *data, uint32_t len);

	/** 同步阻塞自旋等待直到 wait 完成 */
	bool sync(FSyncWait &wait);

	/** 按协商版本发送原始二进制帧（版本一致时零拷贝直发） */
	bool sendRaw(uint32_t clientId, uint32_t negotiatedVersion, uint32_t frameVersion, const uint8_t *data, uint32_t len);

	/** 获取协商后的信封版本（仅主线程调用，无锁） */
	uint32_t envelopeVersion(uint32_t clientId) const;
};

#endif
