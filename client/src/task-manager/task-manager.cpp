#include "task-manager.h"
#include "application/application.h"
#include "connect-manager/connect-manager.h"
#include "event-manager/event-manager.h"
#include "nanotime.h"
#include "system-manager/system-manager.h"

#include <algorithm>
#include <chrono>
#include <cstring>

#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
#include <intrin.h>
#elif defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)
#include <emmintrin.h>
#endif

namespace
{
	/** 同步等待期间单次共享内存轮询最大批处理帧数 */
	constexpr size_t kWaitPollBatchSize = 256U;

	/** 轻量自旋指令提示，降低同步轮询期间流水线竞争 */
	inline void spinPause()
	{
#if defined(_M_IX86) || defined(_M_X64) || defined(__i386__) || defined(__x86_64__)
		_mm_pause();
#elif defined(__aarch64__) || defined(__arm__)
		__asm__ volatile("yield" ::: "memory");
#else
		std::this_thread::yield();
#endif
	}

	/** 将任务安全投递到初始化主线程事件循环 */
	inline void postToMainThread(ThreadDispatchService::Callback cb, void *userData)
	{
		if (Application *app = Application::instance())
		{
			if (app->systemManager() != nullptr && app->systemManager()->threadDispatchService() != nullptr)
			{
				app->systemManager()->threadDispatchService()->post(cb, userData);
			}
		}
	}

	/** 同步请求发包前关闭客户端休眠门控、退出后恢复（保证热路径零 sem_post 且异常/失败也不丢唤醒） */
	struct SyncWaitGateGuard
	{
		ConnectManager *connectManager = nullptr;
		explicit SyncWaitGateGuard(bool active)
		{
			if (active)
			{
				if (Application *app = Application::instance())
				{
					this->connectManager = app->connectManager();
					if (this->connectManager != nullptr)
					{
						this->connectManager->beginSyncWait();
					}
				}
			}
		}
		~SyncWaitGateGuard()
		{
			if (this->connectManager != nullptr)
			{
				this->connectManager->endSyncWait();
			}
		}
	};
}

TaskManager::TaskManager() : FManager()
{
	this->m_callbacks = {};
}

TaskManager::~TaskManager()
{
	if (this->m_alive)
	{
		*this->m_alive = false;
	}
	this->m_callbacks = {};

	for (FSyncWait *wait : this->m_syncWaits)
	{
		wait->ok = false;
		wait->done = true;
	}
	this->m_syncWaits.clear();

	std::vector<PendingEvent *> leftover;
	{
		std::lock_guard<std::mutex> lock(this->m_queueMutex);
		leftover.swap(this->m_pendingEvents);
		this->m_hasPending.store(false);
	}
	for (PendingEvent *event : leftover)
	{
		this->m_eventPool.release(event);
	}
}

void TaskManager::onPlatformTaskDispatch(void *userData)
{
	static_cast<TaskManager *>(userData)->implement();
}

void TaskManager::onHostOpenEvent(void *userData, uint32_t clientId, uint32_t envelopeVersion)
{
	TaskManager *self = static_cast<TaskManager *>(userData);
	if (clientId == 0U)
	{
		return;
	}
	PendingEvent *event = self->m_eventPool.acquire();
	event->type = ETaskEventType::kHostOpen;
	event->clientId = clientId;
	event->envelopeVersion = envelopeVersion;
	{
		std::lock_guard<std::mutex> lock(self->m_queueMutex);
		self->m_pendingEvents.push_back(event);
		self->m_hasPending.store(true);
	}
	/** 始终先于后续 kHostBridge_Bind 投递主线程，确保业务回调拿到 clientId 时版本号已登记 */
	postToMainThread(&TaskManager::onPlatformTaskDispatch, self);
}

void TaskManager::onHostCloseEvent(void *userData, uint32_t clientId)
{
	TaskManager *self = static_cast<TaskManager *>(userData);
	PendingEvent *event = self->m_eventPool.acquire();
	event->type = ETaskEventType::kHostClose;
	event->clientId = clientId;
	{
		std::lock_guard<std::mutex> lock(self->m_queueMutex);
		self->m_pendingEvents.push_back(event);
		self->m_hasPending.store(true);
	}
	if (self->isWaitingSync() == false)
	{
		postToMainThread(&TaskManager::onPlatformTaskDispatch, self);
	}
}

void TaskManager::deliverSyncReply(FSyncWait *wait, const uint8_t *data, uint32_t len)
{
	if (wait->outBuf != nullptr && len <= wait->outCap)
	{
		if (len > 0U)
		{
			std::memcpy(wait->outBuf, data, len);
		}
		wait->outLen = len;
	}
	else if (wait->outReply != nullptr)
	{
		wait->outReply->assign(data, data + len);
		wait->outLen = len;
	}
	wait->ok = true;
	wait->done = true;
}

bool TaskManager::tryConsumeDirectMessage(void *userData, uint32_t clientId, const uint8_t *data, uint32_t len)
{
	TaskManager *self = static_cast<TaskManager *>(userData);
	/** 队列中有更早的后台事件时退回常规路径，严格保持 FIFO 顺序 */
	if (self->m_hasPending.load(std::memory_order_acquire) || self->m_syncWaits.empty())
	{
		return false;
	}
	envelope_t header = {};
	if (envelope_decode(data, len, &header) != ENVELOPE_TRUE ||
		header.type != ENVELOPE_MESSAGE_RESPONSE)
	{
		return false;
	}
	for (auto it = self->m_syncWaits.begin(); it != self->m_syncWaits.end(); ++it)
	{
		FSyncWait *wait = *it;
		if (wait->clientId == clientId && wait->taskId == header.id && wait->seq == header.seq)
		{
			self->m_syncWaits.erase(it);
			deliverSyncReply(wait, data, len);
			return true;
		}
	}
	return false;
}

void TaskManager::onHostMessageEvent(void *userData, uint32_t clientId, const uint8_t *data, uint32_t len)
{
	TaskManager *self = static_cast<TaskManager *>(userData);
	envelope_t envelope = {};
	if (envelope_decode(data, len, &envelope) != ENVELOPE_TRUE)
	{
		return;
	}

	/**
	 * 非直通消息（异步事件、请求、取消等）统一经 m_pendingEvents 延迟到 poll() 退出后再派发，
	 * 确保 JS 回调内嵌套调用 sendSync/sendSyncInto 时 HostConnectionService::m_inPoll 已复位，彻底避免重入死锁。
	 */
	PendingEvent *event = self->m_eventPool.acquire();
	event->type = ETaskEventType::kHostMessage;
	event->clientId = clientId;
	event->raw.assign(data, data + len);
	{
		std::lock_guard<std::mutex> lock(self->m_queueMutex);
		self->m_pendingEvents.push_back(event);
		self->m_hasPending.store(true);
	}
	if (self->isWaitingSync() == false)
	{
		/** 主线程加速通道突发派发循环中 poll() 返回后立刻 flushPending()，跳过多余的 uv_async_send */
		if (self->isMainThread())
		{
			if (Application *app = Application::instance())
			{
				if (app->connectManager() != nullptr && app->connectManager()->isFastChannelDispatching())
				{
					return;
				}
			}
		}
		postToMainThread(&TaskManager::onPlatformTaskDispatch, self);
	}
}

void TaskManager::flushPending()
{
	if (this->m_hasPending.load(std::memory_order_acquire) && this->isMainThread())
	{
		this->implement();
	}
}

void TaskManager::onInit()
{
	this->m_initThreadId = std::this_thread::get_id();
	this->m_envelopeVersion = envelope_proto_version();
	EventManager *eventManager = Application::instance()->eventManager();
	eventManager->on(EEventType::kHostBridge_Open, reinterpret_cast<void *>(&TaskManager::onHostOpenEvent), this);
	eventManager->on(EEventType::kHostBridge_Close, reinterpret_cast<void *>(&TaskManager::onHostCloseEvent), this);
	eventManager->on(EEventType::kHostBridge_RecvMsg, reinterpret_cast<void *>(&TaskManager::onHostMessageEvent), this);
}

void TaskManager::setCallbacks(const FTaskCallbacks &callbacks) { this->m_callbacks = callbacks; }
bool TaskManager::isMainThread() const { return std::this_thread::get_id() == this->m_initThreadId; }

uint32_t TaskManager::envelopeVersion(uint32_t clientId) const
{
	if (clientId != 0U && clientId == this->m_cachedVersionClientId)
	{
		return this->m_cachedNegotiatedVersion;
	}
	const auto client = this->m_hostEnvelopeVersions.find(clientId);
	if (client == this->m_hostEnvelopeVersions.end())
	{
		return 0U;
	}
	const uint32_t version = std::min(this->m_envelopeVersion, client->second);
	this->m_cachedVersionClientId = clientId;
	this->m_cachedNegotiatedVersion = version;
	return version;
}

bool TaskManager::sendRaw(uint32_t clientId, uint32_t negotiatedVersion, uint32_t frameVersion,
						  const uint8_t *data, uint32_t len)
{
	const uint8_t *sendData = data;
	// 当调用方编码的协议版本与当前连接协商版本不一致时，在复用缓冲中原地覆写前 4 字节小端版本号
	if (frameVersion != negotiatedVersion)
	{
		this->m_sendBytes.assign(data, data + len);
		this->m_sendBytes[0] = static_cast<uint8_t>(negotiatedVersion);
		this->m_sendBytes[1] = static_cast<uint8_t>(negotiatedVersion >> 8);
		this->m_sendBytes[2] = static_cast<uint8_t>(negotiatedVersion >> 16);
		this->m_sendBytes[3] = static_cast<uint8_t>(negotiatedVersion >> 24);
		sendData = this->m_sendBytes.data();
	}
	return Application::instance()->connectManager()->sendBinaryMsg(clientId, sendData, len);
}

void TaskManager::implement()
{
	if (this->m_hasPending.load() == false)
	{
		return;
	}

	std::vector<PendingEvent *> batch;
	{
		std::lock_guard<std::mutex> lock(this->m_queueMutex);
		batch.swap(this->m_pendingEvents);
		this->m_hasPending.store(false);
	}

	const std::shared_ptr<bool> alive = this->m_alive;
	for (PendingEvent *event : batch)
	{
		if (*alive == false)
		{
			break;
		}
		const ETaskEventType type = event->type;
		const uint32_t clientId = event->clientId;
		const uint32_t envelopeVersion = event->envelopeVersion;
		std::vector<uint8_t> raw;
		raw.swap(event->raw);
		this->m_eventPool.release(event);

		switch (type)
		{
		case ETaskEventType::kHostOpen:
			this->m_hostEnvelopeVersions[clientId] = envelopeVersion;
			this->m_cachedVersionClientId = clientId;
			this->m_cachedNegotiatedVersion = std::min(this->m_envelopeVersion, envelopeVersion);
			break;
		case ETaskEventType::kHostClose:
			this->m_hostEnvelopeVersions.erase(clientId);
			if (this->m_cachedVersionClientId == clientId)
			{
				this->m_cachedVersionClientId = 0U;
				this->m_cachedNegotiatedVersion = 0U;
			}
			for (auto it = this->m_syncWaits.begin(); it != this->m_syncWaits.end();)
			{
				if ((*it)->clientId == clientId)
				{
					(*it)->ok = false;
					(*it)->done = true;
					it = this->m_syncWaits.erase(it);
				}
				else
				{
					++it;
				}
			}
			if (this->m_callbacks.onClose != nullptr)
			{
				this->m_callbacks.onClose(this->m_callbacks.userData, clientId);
			}
			break;
		case ETaskEventType::kHostMessage:
			this->handleMessage(clientId, raw.data(), static_cast<uint32_t>(raw.size()));
			break;
		}
	}
}

void TaskManager::handleMessage(uint32_t clientId, const uint8_t *data, uint32_t len)
{
	envelope_t header = {};
	if (envelope_decode(data, len, &header) != ENVELOPE_TRUE)
	{
		return;
	}

	if (header.type == ENVELOPE_MESSAGE_RESPONSE)
	{
		for (auto it = this->m_syncWaits.begin(); it != this->m_syncWaits.end(); ++it)
		{
			FSyncWait *wait = *it;
			if (wait->clientId == clientId && wait->taskId == header.id && wait->seq == header.seq)
			{
				this->m_syncWaits.erase(it);
				deliverSyncReply(wait, data, len);
				return;
			}
		}
	}
	else if (header.type == ENVELOPE_MESSAGE_CANCEL)
	{
		bool consumed = false;
		for (auto it = this->m_syncWaits.begin(); it != this->m_syncWaits.end();)
		{
			FSyncWait *wait = *it;
			if (wait->clientId == clientId && wait->taskId == header.id &&
				(header.seq == 0ULL || wait->seq == header.seq))
			{
				wait->ok = false;
				wait->done = true;
				it = this->m_syncWaits.erase(it);
				consumed = true;
			}
			else
			{
				++it;
			}
		}
		if (consumed == true)
		{
			return;
		}
	}

	if (this->m_callbacks.onMessage != nullptr)
	{
		this->m_callbacks.onMessage(this->m_callbacks.userData, clientId, data, len);
	}
}

bool TaskManager::sync(FSyncWait &wait)
{
	this->m_waitDepth.fetch_add(1U);

	ConnectManager *connectManager = Application::instance()->connectManager();
	bool hasDeadline = false;
	std::chrono::steady_clock::time_point spinDeadline;
	uint32_t idleSpins = 0U;
	while (wait.done == false)
	{
		bool hadQueued = false;
		if (this->m_hasPending.load(std::memory_order_acquire))
		{
			hadQueued = true;
			this->implement();
			if (wait.done == true)
			{
				break;
			}
		}
		const size_t polled = connectManager->poll(kWaitPollBatchSize, &TaskManager::tryConsumeDirectMessage, this);
		if (wait.done == true)
		{
			break;
		}
		if (hadQueued || polled > 0U)
		{
			idleSpins = 0U;
			hasDeadline = false;
			continue;
		}
		// 每空转 64 次采样一次单调时钟；连续 500us 无活动后退避为 500us 纳秒级休眠
		if ((++idleSpins & 0x3FU) == 0U)
		{
			const auto now = std::chrono::steady_clock::now();
			if (!hasDeadline)
			{
				spinDeadline = now + std::chrono::microseconds(500);
				hasDeadline = true;
			}
			else if (now >= spinDeadline)
			{
				nanotime_sleep(UINT64_C(500000));
				continue;
			}
		}
		spinPause();
	}

	this->m_waitDepth.fetch_sub(1U);
	if (this->isWaitingSync() == false && this->m_hasPending.load(std::memory_order_acquire) == true)
	{
		postToMainThread(&TaskManager::onPlatformTaskDispatch, this);
	}
	return wait.ok;
}

bool TaskManager::send(uint32_t clientId, const uint8_t *data, uint32_t len)
{
	envelope_t header = {};
	if (this->isMainThread() == false ||
		envelope_decode(data, len, &header) != ENVELOPE_TRUE)
	{
		return false;
	}
	const uint32_t version = this->envelopeVersion(clientId);
	if (version == 0U || this->sendRaw(clientId, version, header.version, data, len) == false)
	{
		return false;
	}

	if (header.type == ENVELOPE_MESSAGE_CANCEL && header.id != 0ULL)
	{
		for (auto it = this->m_syncWaits.begin(); it != this->m_syncWaits.end();)
		{
			FSyncWait *wait = *it;
			if (wait->clientId == clientId && wait->taskId == header.id &&
				(header.seq == 0ULL || wait->seq == header.seq))
			{
				wait->ok = false;
				wait->done = true;
				it = this->m_syncWaits.erase(it);
			}
			else
			{
				++it;
			}
		}
	}
	return true;
}

bool TaskManager::sendSync(uint32_t clientId, const uint8_t *data, uint32_t len, std::vector<uint8_t> &outReply)
{
	outReply.clear();
	envelope_t header = {};
	if (this->isMainThread() == false ||
		envelope_decode(data, len, &header) != ENVELOPE_TRUE ||
		header.id == 0ULL)
	{
		return false;
	}
	const uint32_t version = this->envelopeVersion(clientId);
	if (version == 0U)
	{
		return false;
	}

	SyncWaitGateGuard syncGate(!this->isWaitingSync());
	FSyncWait wait = {};
	wait.clientId = clientId;
	wait.taskId = header.id;
	wait.seq = header.seq;
	wait.outReply = &outReply;
	this->m_syncWaits.push_back(&wait);

	if (this->sendRaw(clientId, version, header.version, data, len) == false)
	{
		this->m_syncWaits.pop_back();
		return false;
	}
	return this->sync(wait);
}

int32_t TaskManager::sendSyncInto(
	uint32_t clientId, const uint8_t *data, uint32_t len,
	uint8_t *replyBuf, uint32_t replyCap, std::vector<uint8_t> &overflowOut)
{
	overflowOut.clear();
	envelope_t header = {};
	if (this->isMainThread() == false ||
		envelope_decode(data, len, &header) != ENVELOPE_TRUE ||
		header.id == 0ULL)
	{
		return 0;
	}
	const uint32_t version = this->envelopeVersion(clientId);
	if (version == 0U)
	{
		return 0;
	}

	SyncWaitGateGuard syncGate(!this->isWaitingSync());
	FSyncWait wait = {};
	wait.clientId = clientId;
	wait.taskId = header.id;
	wait.seq = header.seq;
	wait.outBuf = replyBuf;
	wait.outCap = replyCap;
	wait.outReply = &overflowOut;
	this->m_syncWaits.push_back(&wait);

	if (this->sendRaw(clientId, version, header.version, data, len) == false)
	{
		this->m_syncWaits.pop_back();
		return 0;
	}
	if (!this->sync(wait) || wait.outLen == 0U)
	{
		return 0;
	}
	if (wait.outLen <= replyCap && overflowOut.empty())
	{
		return static_cast<int32_t>(wait.outLen);
	}
	return -static_cast<int32_t>(wait.outLen);
}

int32_t TaskManager::sendSyncFast(
	uint32_t clientId, const uint8_t *data, uint32_t len,
	uint64_t taskId, uint32_t frameVersion,
	uint8_t *replyBuf, uint32_t replyCap, std::vector<uint8_t> &overflowOut)
{
	overflowOut.clear();
	if (this->isMainThread() == false || data == nullptr || len < 32U || taskId == 0ULL)
	{
		return 0;
	}
	const uint32_t version = this->envelopeVersion(clientId);
	if (version == 0U)
	{
		return 0;
	}

	SyncWaitGateGuard syncGate(!this->isWaitingSync());
	FSyncWait wait = {};
	wait.clientId = clientId;
	wait.taskId = taskId;
	wait.seq = 0ULL;
	wait.outBuf = replyBuf;
	wait.outCap = replyCap;
	wait.outReply = &overflowOut;
	this->m_syncWaits.push_back(&wait);

	if (this->sendRaw(clientId, version, frameVersion, data, len) == false)
	{
		this->m_syncWaits.pop_back();
		return 0;
	}
	if (!this->sync(wait) || wait.outLen == 0U)
	{
		return 0;
	}
	if (wait.outLen <= replyCap && overflowOut.empty())
	{
		return static_cast<int32_t>(wait.outLen);
	}
	return -static_cast<int32_t>(wait.outLen);
}
