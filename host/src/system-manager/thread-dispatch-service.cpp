#include "thread-dispatch-service.h"
#include "application/application.h"
#include "task-manager/task-manager.h"
#include <condition_variable>
#include <stdexcept>
#include <utility>
#if !defined(__EMSCRIPTEN__)
#if defined(_WIN32)
#include "thread-dispatch/windows-thread-dispatch.h"
#elif defined(__APPLE__)
#include "thread-dispatch/mac-thread-dispatch.h"
#endif
#endif

namespace runtime
{

#if !defined(__EMSCRIPTEN__)
/** EXTERNAL 模式派发器：通过原子合并标志去重，在后台线程触发宿主提供的 onWakeup 通知 */
class FExternalThreadDispatch : public FThreadDispatch
{
public:
	FExternalThreadDispatch(runtime_wakeup_callback_t onWakeup, void *userData)
		: m_onWakeup(onWakeup), m_userData(userData), m_wakeupPending(false), m_active(false)
	{
	}

	bool start(std::function<void()> handler) override
	{
		if (!handler)
		{
			return false;
		}
		std::lock_guard<std::mutex> lock(this->m_mutex);
		this->m_wakeupPending.store(false, std::memory_order_release);
		this->m_active = true;
		return true;
	}

	void stop() override
	{
		std::lock_guard<std::mutex> lock(this->m_mutex);
		this->m_active = false;
		this->m_wakeupPending.store(false, std::memory_order_release);
	}

	void wakeup() override
	{
		if (this->m_wakeupPending.exchange(true, std::memory_order_seq_cst))
		{
			return;
		}
		runtime_wakeup_callback_t cb = NULL;
		void *ud = NULL;
		{
			std::lock_guard<std::mutex> lock(this->m_mutex);
			if (!this->m_active)
			{
				this->m_wakeupPending.store(false, std::memory_order_release);
				return;
			}
			cb = this->m_onWakeup;
			ud = this->m_userData;
		}
		if (cb != NULL)
		{
			try
			{
				cb(ud);
			}
			catch (...)
			{
			}
		}
	}

	/** 必须在排空队列前重置唤醒标志（seq_cst 保证与 post/wakeup 之间无丢失唤醒） */
	void clearWakeupPending()
	{
		this->m_wakeupPending.exchange(false, std::memory_order_seq_cst);
	}

private:
	runtime_wakeup_callback_t m_onWakeup;
	void *m_userData;
	std::mutex m_mutex;
	std::atomic_bool m_wakeupPending;
	bool m_active;
};

/** OWNED 模式派发器：共享状态由 shared_ptr 持有，确保跨线程 runtime_stop 与 runtime_destroy 并发安全 */
class FOwnedThreadDispatch : public FThreadDispatch
{
public:
	struct FState
	{
		std::mutex mutex;
		std::condition_variable cv;
		bool active = false;
		bool wakeupPending = false;
		bool stopRequested = false;

		void requestStop()
		{
			{
				std::lock_guard<std::mutex> lock(this->mutex);
				this->stopRequested = true;
			}
			this->cv.notify_all();
		}
	};

	FOwnedThreadDispatch()
		: m_state(std::make_shared<FState>())
	{
	}

	static void requestActiveStop()
	{
		std::shared_ptr<FState> state;
		{
			std::lock_guard<std::mutex> lock(activeStateMutex());
			state = activeStateSlot();
		}
		if (state)
		{
			state->requestStop();
		}
	}

	bool start(std::function<void()> handler) override
	{
		if (!handler)
		{
			return false;
		}
		{
			std::lock_guard<std::mutex> lock(this->m_state->mutex);
			this->m_state->active = true;
			this->m_state->wakeupPending = false;
			this->m_state->stopRequested = false;
		}
		{
			std::lock_guard<std::mutex> lock(activeStateMutex());
			activeStateSlot() = this->m_state;
		}
		return true;
	}

	void stop() override
	{
		{
			std::lock_guard<std::mutex> lock(activeStateMutex());
			if (activeStateSlot() == this->m_state)
			{
				activeStateSlot().reset();
			}
		}
		{
			std::lock_guard<std::mutex> lock(this->m_state->mutex);
			this->m_state->active = false;
			this->m_state->stopRequested = true;
			this->m_state->wakeupPending = false;
		}
		this->m_state->cv.notify_all();
	}

	void wakeup() override
	{
		{
			std::lock_guard<std::mutex> lock(this->m_state->mutex);
			if (!this->m_state->active)
			{
				return;
			}
			this->m_state->wakeupPending = true;
		}
		this->m_state->cv.notify_all();
	}

	bool waitForWakeup()
	{
		std::unique_lock<std::mutex> lock(this->m_state->mutex);
		this->m_state->cv.wait(lock, [this]() {
			return this->m_state->wakeupPending || this->m_state->stopRequested || !this->m_state->active;
		});
		if (this->m_state->stopRequested || !this->m_state->active)
		{
			return false;
		}
		this->m_state->wakeupPending = false;
		return true;
	}

	void clearWakeupPending()
	{
		std::lock_guard<std::mutex> lock(this->m_state->mutex);
		this->m_state->wakeupPending = false;
	}

	bool isStopRequested() const
	{
		std::lock_guard<std::mutex> lock(this->m_state->mutex);
		return this->m_state->stopRequested || !this->m_state->active;
	}

private:
	static std::mutex &activeStateMutex()
	{
		static std::mutex s_mutex;
		return s_mutex;
	}

	static std::shared_ptr<FState> &activeStateSlot()
	{
		static std::shared_ptr<FState> s_state;
		return s_state;
	}

	std::shared_ptr<FState> m_state;
};
#else
/** 单线程 WASM 同步回环派发（带防重入队列收敛） */
class FWasmThreadDispatch : public FThreadDispatch
{
public:
	bool start(std::function<void()> handler) override
	{
		if (!handler)
		{
			return false;
		}
		this->m_handler = std::move(handler);
		this->m_running = true;
		this->m_draining = false;
		this->m_pending = false;
		return true;
	}

	void stop() override
	{
		this->m_running = false;
		this->m_pending = false;
		this->m_handler = nullptr;
	}

	void wakeup() override
	{
		if (!this->m_running || !this->m_handler)
		{
			return;
		}
		if (this->m_draining)
		{
			this->m_pending = true;
			return;
		}
		this->m_draining = true;
		do
		{
			this->m_pending = false;
			if (this->m_running && this->m_handler)
			{
				this->m_handler();
			}
		} while (this->m_running && this->m_pending);
		this->m_draining = false;
	}

private:
	std::function<void()> m_handler;
	bool m_running = false;
	bool m_draining = false;
	bool m_pending = false;
};
#endif

FThreadDispatchService::FThreadDispatchService(const FThreadDispatchConfig &config)
	: m_config(config), m_accepting(false), m_runningLoop(false)
{
}

FThreadDispatchService::~FThreadDispatchService()
{
	this->stop();
}

bool FThreadDispatchService::isModeSupported(runtime_dispatch_mode_t mode)
{
#if defined(__EMSCRIPTEN__)
	return mode == RUNTIME_DISPATCH_EXTERNAL;
#elif defined(_WIN32) || defined(__APPLE__)
	return mode == RUNTIME_DISPATCH_PLATFORM ||
		   mode == RUNTIME_DISPATCH_EXTERNAL ||
		   mode == RUNTIME_DISPATCH_OWNED;
#else
	/** Linux 无统一 OS 级主线程消息循环，仅支持 EXTERNAL 与 OWNED 模式 */
	return mode == RUNTIME_DISPATCH_EXTERNAL ||
		   mode == RUNTIME_DISPATCH_OWNED;
#endif
}

void FThreadDispatchService::requestGlobalStop()
{
#if !defined(__EMSCRIPTEN__)
	FOwnedThreadDispatch::requestActiveStop();
#endif
}

void FThreadDispatchService::onInit()
{
	if (this->m_accepting.load())
	{
		return;
	}
	if (!FThreadDispatchService::isModeSupported(this->m_config.mode))
	{
		throw std::runtime_error("Unsupported main-thread dispatch mode for this platform");
	}

	this->m_ownerThread = std::this_thread::get_id();
#if defined(__EMSCRIPTEN__)
	this->m_dispatch.reset(new FWasmThreadDispatch());
#else
	if (this->m_config.mode == RUNTIME_DISPATCH_PLATFORM)
	{
#if defined(_WIN32)
		this->m_dispatch.reset(new FWinThreadDispatch());
#elif defined(__APPLE__)
		this->m_dispatch.reset(new FMacThreadDispatch());
#endif
	}
	else if (this->m_config.mode == RUNTIME_DISPATCH_EXTERNAL)
	{
		this->m_dispatch.reset(new FExternalThreadDispatch(this->m_config.onWakeup, this->m_config.wakeupUserData));
	}
	else if (this->m_config.mode == RUNTIME_DISPATCH_OWNED)
	{
		this->m_dispatch.reset(new FOwnedThreadDispatch());
	}
#endif

	if (!this->m_dispatch || !this->m_dispatch->start([this]() { this->process(); }))
	{
		this->m_dispatch.reset();
		throw std::runtime_error("Failed to start the main-thread dispatch service");
	}
	this->m_accepting.store(true);
}

void FThreadDispatchService::stop()
{
	this->m_accepting.store(false);
	this->m_runningLoop.store(false);
	if (this->m_dispatch)
	{
		this->m_dispatch->stop();
		this->m_dispatch.reset();
	}
	this->m_ownerThread = std::thread::id();

	std::vector<std::function<void()>> dropped;
	{
		std::lock_guard<std::mutex> lock(this->m_tasksMutex);
		dropped.swap(this->m_tasks);
	}
}

runtime_dispatch_mode_t FThreadDispatchService::mode() const
{
	return this->m_config.mode;
}

bool FThreadDispatchService::isOwnerThread() const
{
	return this->m_accepting.load() && this->m_ownerThread == std::this_thread::get_id();
}

bool FThreadDispatchService::post(std::function<void()> task)
{
	if (!task)
	{
		return false;
	}

	try
	{
		{
			std::lock_guard<std::mutex> lock(this->m_tasksMutex);
			if (!this->m_accepting.load())
			{
				return false;
			}
			this->m_tasks.push_back(std::move(task));
		}
		if (pApplication != NULL && pApplication->taskManager() != NULL && pApplication->taskManager()->isInSyncWait())
		{
			pApplication->taskManager()->notifySyncWaiters();
		}
		this->m_dispatch->wakeup();
		return true;
	}
	catch (...)
	{
		return false;
	}
}

bool FThreadDispatchService::post(FCallback callback, void *userData)
{
	if (callback == NULL)
	{
		return false;
	}
	return this->post([callback, userData]() { callback(userData); });
}

bool FThreadDispatchService::process()
{
	if (this->m_ownerThread != std::this_thread::get_id())
	{
		return false;
	}

	std::vector<std::function<void()>> tasks;
	{
		std::lock_guard<std::mutex> lock(this->m_tasksMutex);
		tasks.swap(this->m_tasks);
	}
	if (tasks.empty())
	{
		return false;
	}
	for (const auto &task : tasks)
	{
		if (!this->m_accepting.load())
		{
			break;
		}
		try
		{
			task();
		}
		catch (...)
		{
		}
	}
	return true;
}

bool FThreadDispatchService::poll()
{
	if (!this->isOwnerThread() || this->m_config.mode != RUNTIME_DISPATCH_EXTERNAL)
	{
		return false;
	}
#if !defined(__EMSCRIPTEN__)
	auto *dispatch = static_cast<FExternalThreadDispatch *>(this->m_dispatch.get());
	if (dispatch != NULL)
	{
		dispatch->clearWakeupPending();
	}
#endif
	return this->process();
}

bool FThreadDispatchService::beginRun()
{
#if !defined(__EMSCRIPTEN__)
	if (!this->isOwnerThread() || this->m_config.mode != RUNTIME_DISPATCH_OWNED)
	{
		return false;
	}
	if (this->m_runningLoop.exchange(true))
	{
		return false;
	}
	auto *dispatch = static_cast<FOwnedThreadDispatch *>(this->m_dispatch.get());
	if (dispatch != NULL)
	{
		dispatch->clearWakeupPending();
	}
	return true;
#else
	return false;
#endif
}

void FThreadDispatchService::endRun()
{
	this->m_runningLoop.store(false);
}

bool FThreadDispatchService::waitForWakeup()
{
#if !defined(__EMSCRIPTEN__)
	if (!this->isOwnerThread() || this->m_config.mode != RUNTIME_DISPATCH_OWNED)
	{
		return false;
	}
	auto *dispatch = static_cast<FOwnedThreadDispatch *>(this->m_dispatch.get());
	if (dispatch == NULL)
	{
		return false;
	}
	return dispatch->waitForWakeup();
#else
	return false;
#endif
}
} // namespace runtime
