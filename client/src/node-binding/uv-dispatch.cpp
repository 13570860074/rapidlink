#include "uv-dispatch.h"

namespace
{
    /** 同一线程可反复销毁、重建 Application，旧句柄的关闭回调仍可能排在队列中。 */
    struct PendingCloses
    {
        size_t count = 0;
        ThreadDispatchService::Callback callback = nullptr;
        void *userData = nullptr;
    };
    thread_local PendingCloses g_closes;

    void finishClose()
    {
        if (--g_closes.count == 0 && g_closes.callback != nullptr)
        {
            const auto pending = g_closes;
            g_closes = {};
            pending.callback(pending.userData);
        }
    }
} // namespace

ThreadDispatchService::ThreadDispatchService() = default;

ThreadDispatchService::~ThreadDispatchService()
{
    this->stop();
}

/* -------------------------------------------------------------------------- */
/* 生命周期管理                                                                */
/* -------------------------------------------------------------------------- */

bool ThreadDispatchService::start(uv_loop_t *loop)
{
    if (loop == nullptr || this->m_running.load(std::memory_order_acquire))
    {
        return false;
    }

    AsyncState *state = new AsyncState();
    state->service = this;
    if (uv_async_init(loop, &state->handle, &ThreadDispatchService::onAsync) != 0)
    {
        delete state;
        return false;
    }
    state->handle.data = state;
    /** unref 保证空闲调度句柄不会阻止 Node 进程退出 */
    uv_unref(reinterpret_cast<uv_handle_t *>(&state->handle));

    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        this->m_loop = loop;
        this->m_async = state;
    }
    this->m_running.store(true, std::memory_order_release);
    return true;
}

void ThreadDispatchService::stop()
{
    this->m_running.store(false, std::memory_order_release);
    this->stopTimer();
    this->m_refCount = 0U;

    AsyncState *state = nullptr;
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        state = this->m_async;
        this->m_async = nullptr;
        this->m_pending.clear();
        this->m_loop = nullptr;
    }
    if (state != nullptr)
    {
        state->service = nullptr;
        ++g_closes.count;
        uv_close(reinterpret_cast<uv_handle_t *>(&state->handle), &ThreadDispatchService::onAsyncClosed);
    }
}

void ThreadDispatchService::afterPendingCloses(Callback callback, void *userData)
{
    if (g_closes.count == 0)
    {
        callback(userData);
        return;
    }
    g_closes.callback = callback;
    g_closes.userData = userData;
}

/* -------------------------------------------------------------------------- */
/* 跨线程投递与按需巡检定时器                                                   */
/* -------------------------------------------------------------------------- */

void ThreadDispatchService::post(Callback callback, void *userData)
{
    if (callback == nullptr || !this->m_running.load(std::memory_order_acquire))
    {
        return;
    }

    std::lock_guard<std::mutex> lock(this->m_mutex);
    if (this->m_async == nullptr)
    {
        return;
    }
    /** 对相同的待执行投递合并去重，避免高频数据到达时队列重复堆积 */
    for (const PostItem &item : this->m_pending)
    {
        if (item.callback == callback && item.userData == userData)
        {
            return;
        }
    }
    this->m_pending.push_back(PostItem{callback, userData});
    uv_async_send(&this->m_async->handle);
}

void ThreadDispatchService::startTimer(Callback callback, void *userData, uint32_t intervalMs)
{
    if (callback == nullptr || intervalMs == 0U || !this->m_running.load(std::memory_order_acquire) ||
        this->m_loop == nullptr)
    {
        return;
    }
    if (this->m_timer == nullptr)
    {
        TimerState *timer = new TimerState();
        timer->service = this;
        if (uv_timer_init(this->m_loop, &timer->handle) != 0)
        {
            delete timer;
            return;
        }
        timer->handle.data = timer;
        /** 巡检定时器仅在存在活跃握手会话期间启动，保持 ref 确保 Node 不会在等待握手完成前退出 */
        this->m_timer = timer;
    }
    this->m_timer->callback = callback;
    this->m_timer->userData = userData;
    uv_timer_start(&this->m_timer->handle, &ThreadDispatchService::onTimer, intervalMs, intervalMs);
}

void ThreadDispatchService::stopTimer()
{
    if (this->m_timer == nullptr)
    {
        return;
    }
    TimerState *timer = this->m_timer;
    this->m_timer = nullptr;
    timer->service = nullptr;
    timer->callback = nullptr;
    timer->userData = nullptr;
    uv_timer_stop(&timer->handle);
    ++g_closes.count;
    uv_close(reinterpret_cast<uv_handle_t *>(&timer->handle), &ThreadDispatchService::onTimerClosed);
}

void ThreadDispatchService::ref()
{
    ++this->m_refCount;
    if (this->m_refCount == 1U && this->m_async != nullptr)
    {
        uv_ref(reinterpret_cast<uv_handle_t *>(&this->m_async->handle));
    }
}

void ThreadDispatchService::unref()
{
    if (this->m_refCount == 0U)
    {
        return;
    }
    --this->m_refCount;
    if (this->m_refCount == 0U && this->m_async != nullptr)
    {
        uv_unref(reinterpret_cast<uv_handle_t *>(&this->m_async->handle));
    }
}

/* -------------------------------------------------------------------------- */
/* libuv 回调入口                                                              */
/* -------------------------------------------------------------------------- */

void ThreadDispatchService::onAsync(uv_async_t *handle)
{
    if (handle == nullptr || handle->data == nullptr)
    {
        return;
    }
    AsyncState *state = static_cast<AsyncState *>(handle->data);
    ThreadDispatchService *self = state->service;
    if (self == nullptr || !self->m_running.load(std::memory_order_acquire))
    {
        return;
    }

    /** 锁内交换出本批任务后解锁执行，允许回调内再次调用 post() 或 stop() */
    std::vector<PostItem> items;
    {
        std::lock_guard<std::mutex> lock(self->m_mutex);
        items.swap(self->m_pending);
    }
    for (const PostItem &item : items)
    {
        if (state->service == nullptr || state->service->m_running.load(std::memory_order_acquire) == false)
        {
            break;
        }
        if (item.callback != nullptr)
        {
            item.callback(item.userData);
        }
    }
}

void ThreadDispatchService::onTimer(uv_timer_t *handle)
{
    if (handle == nullptr || handle->data == nullptr)
    {
        return;
    }
    TimerState *timer = static_cast<TimerState *>(handle->data);
    if (timer->service != nullptr && timer->service->m_running.load(std::memory_order_acquire) &&
        timer->callback != nullptr)
    {
        timer->callback(timer->userData);
    }
}

void ThreadDispatchService::onAsyncClosed(uv_handle_t *handle)
{
    if (handle != nullptr && handle->data != nullptr)
    {
        delete static_cast<AsyncState *>(handle->data);
    }
    finishClose();
}

void ThreadDispatchService::onTimerClosed(uv_handle_t *handle)
{
    if (handle != nullptr && handle->data != nullptr)
    {
        delete static_cast<TimerState *>(handle->data);
    }
    finishClose();
}
