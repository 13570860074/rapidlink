#pragma once
#include "dispatch/thread-dispatch.h"
#include "protocol/runtime-types.h"
#include <atomic>
#include <mutex>

namespace rapidlink
{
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
        void clearWakeupPending() { this->m_wakeupPending.exchange(false, std::memory_order_seq_cst); }

      private:
        runtime_wakeup_callback_t m_onWakeup;
        void *m_userData;
        std::mutex m_mutex;
        std::atomic_bool m_wakeupPending;
        bool m_active;
    };
} // namespace rapidlink
