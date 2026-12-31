#include "mac-thread-dispatch.h"

#ifdef __APPLE__

#include <CoreFoundation/CoreFoundation.h>
#include <mutex>
#include <utility>

namespace rapidlink
{
    struct FMacThreadDispatch::FState
    {
        std::mutex mutex;
        std::function<void()> handler;
        CFRunLoopSourceRef source = nullptr;
        bool wakeupPending = false;
    };

    FMacThreadDispatch::FMacThreadDispatch() : m_state(new FState()) {}

    FMacThreadDispatch::~FMacThreadDispatch()
    {
        this->stop();
    }

    bool FMacThreadDispatch::start(std::function<void()> handler)
    {
        if (!handler || CFRunLoopGetCurrent() != CFRunLoopGetMain())
        {
            return false;
        }
        std::lock_guard<std::mutex> lock(this->m_state->mutex);
        CFRunLoopSourceContext context = {};
        context.info = this->m_state.get();
        context.perform = &FMacThreadDispatch::invoke;
        auto source = CFRunLoopSourceCreate(nullptr, 0, &context);
        if (!source)
        {
            return false;
        }
        this->m_state->handler = std::move(handler);
        this->m_state->source = source;
        CFRunLoopAddSource(CFRunLoopGetMain(), source, kCFRunLoopCommonModes);
        return true;
    }

    void FMacThreadDispatch::stop()
    {
        // 在所属线程注销事件源。已发信号但尚未派发的唤醒也会失效，卸载后不会再进入 invoke。
        std::lock_guard<std::mutex> lock(this->m_state->mutex);
        if (auto source = this->m_state->source)
        {
            CFRunLoopSourceInvalidate(source);
            CFRelease(source);
            this->m_state->source = nullptr;
            this->m_state->wakeupPending = false;
            this->m_state->handler = nullptr;
        }
    }

    void FMacThreadDispatch::wakeup()
    {
        std::lock_guard<std::mutex> lock(this->m_state->mutex);
        if (this->m_state->source && !this->m_state->wakeupPending)
        {
            this->m_state->wakeupPending = true;
            CFRunLoopSourceSignal(this->m_state->source);
            CFRunLoopWakeUp(CFRunLoopGetMain());
        }
    }

    void FMacThreadDispatch::invoke(void *context)
    {
        // 回调内可请求销毁。先复制处理函数，返回时不再访问事件源和所属对象。
        auto *state = static_cast<FState *>(context);
        try
        {
            std::function<void()> handler;
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                state->wakeupPending = false;
                handler = state->handler;
            }
            if (handler)
            {
                handler();
            }
        }
        catch (...)
        {
        }
    }
} // namespace rapidlink

#endif
