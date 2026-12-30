#include "mac-thread-dispatch.h"

#ifdef __APPLE__

#include <dispatch/dispatch.h>
#include <mutex>
#include <utility>

namespace rapidlink
{

	/** GCD 异步投递共享状态（通过 shared_ptr 延长生命周期，避免 stop() 与主队列待执行回调竞态） */
	struct FMacThreadDispatch::FState
	{
		std::mutex mutex;
		std::function<void()> handler;
		bool active = false;
		bool wakeupPending = false;
	};

	FMacThreadDispatch::FMacThreadDispatch()
		: m_state(std::make_shared<FState>())
	{
	}

	FMacThreadDispatch::~FMacThreadDispatch()
	{
		this->stop();
	}

	bool FMacThreadDispatch::start(std::function<void()> handler)
	{
		if (!handler)
		{
			return false;
		}

		std::lock_guard<std::mutex> lock(this->m_state->mutex);
		this->m_state->handler = std::move(handler);
		this->m_state->active = true;
		return true;
	}

	void FMacThreadDispatch::stop()
	{
		std::lock_guard<std::mutex> lock(this->m_state->mutex);
		this->m_state->active = false;
		this->m_state->handler = nullptr;
	}

	void FMacThreadDispatch::wakeup()
	{
		{
			// 合并尚未在主队列消费的唤醒请求，避免高频投递积压 GCD 任务
			std::lock_guard<std::mutex> lock(this->m_state->mutex);
			if (!this->m_state->active || this->m_state->wakeupPending)
			{
				return;
			}
			this->m_state->wakeupPending = true;
		}
		auto *context = new std::shared_ptr<FState>(this->m_state);
		dispatch_async_f(dispatch_get_main_queue(), context, &FMacThreadDispatch::invoke);
	}

	/** GCD 主队列回调入口：托管释放堆上 shared_ptr 副本并在锁外执行排空处理函数 */
	void FMacThreadDispatch::invoke(void *context)
	{
		std::unique_ptr<std::shared_ptr<FState>> holder(static_cast<std::shared_ptr<FState> *>(context));
		std::function<void()> handler;
		{
			std::lock_guard<std::mutex> lock((*holder)->mutex);
			(*holder)->wakeupPending = false;
			if (!(*holder)->active)
			{
				return;
			}
			handler = (*holder)->handler;
		}

		if (handler)
		{
			try
			{
				handler();
			}
			catch (...)
			{
			}
		}
	}
} // namespace rapidlink

#endif
