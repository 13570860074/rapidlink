#include "thread-dispatch-service.h"
#include "application/application.h"
#include "task-manager/task-manager.h"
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
	: m_config(config), m_accepting(false)
{
}

FThreadDispatchService::~FThreadDispatchService()
{
	this->stop();
}

bool FThreadDispatchService::isModeSupported(EDispatchMode mode)
{
#if defined(__EMSCRIPTEN__)
	return mode == EDispatchMode::External;
#elif defined(_WIN32) || defined(__APPLE__)
	return mode == EDispatchMode::Platform ||
		   mode == EDispatchMode::External;
#else
	/** Linux 无统一 OS 级主线程消息循环，仅支持 External 模式 */
	return mode == EDispatchMode::External;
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
	if (this->m_config.mode == EDispatchMode::Platform)
	{
#if defined(_WIN32)
		this->m_dispatch.reset(new FWinThreadDispatch());
#elif defined(__APPLE__)
		this->m_dispatch.reset(new FMacThreadDispatch());
#endif
	}
	else if (this->m_config.mode == EDispatchMode::External)
	{
		this->m_dispatch.reset(new FExternalThreadDispatch(this->m_config.onWakeup, this->m_config.wakeupUserData));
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

EDispatchMode FThreadDispatchService::mode() const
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
	if (!this->isOwnerThread() || this->m_config.mode != EDispatchMode::External)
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
} // namespace runtime
