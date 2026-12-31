#pragma once
#include "dispatch/external-dispatch.h"
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

/** 外部循环只接收唤醒信号。poll 在所有者线程按批执行，握手结束后不再定时唤醒。 */
class ThreadDispatchService
{
  public:
    using Callback = void (*)(void *);
    ThreadDispatchService(runtime_wakeup_callback_t wake, void *user) : m_wake(wake, user)
    {
        m_wake.start([] {});
    }
    ~ThreadDispatchService()
    {
        stopTimer();
        m_wake.stop();
    }

    /** 同一回调和上下文只排队一次。回调负责排空自己的消息队列，通知次数不代表消息数。 */
    void post(Callback fn, void *user)
    {
        {
            std::lock_guard<std::mutex> guard(m_mutex);
            for (const auto &item : m_queue)
            {
                if (item.fn == fn && item.user == user)
                {
                    return;
                }
            }
            m_queue.push_back({fn, user});
        }
        m_wake.wakeup();
    }

    bool poll()
    {
        // 先清唤醒标记再取队列。此后并发投递的工作要么进入本批，要么能触发下一次唤醒。
        m_wake.clearWakeupPending();
        std::vector<Item> ready;
        {
            std::lock_guard<std::mutex> guard(m_mutex);
            ready.swap(m_queue);
        }
        // 用户回调可能再次 post，执行期间不能持有队列锁。
        for (const auto &item : ready)
        {
            item.fn(item.user);
        }
        return !ready.empty();
    }

    void startTimer(Callback fn, void *user, uint32_t interval)
    {
        stopTimer();
        m_stop = false;
        m_timer = std::thread([this, fn, user, interval] {
            std::unique_lock<std::mutex> lock(m_mutex);
            while (!m_cv.wait_for(lock, std::chrono::milliseconds(interval), [this] { return m_stop; }))
            {
                // post 会获取同一把锁，定时线程只负责投递，不执行握手逻辑。
                lock.unlock();
                post(fn, user);
                lock.lock();
            }
        });
    }

    void stopTimer()
    {
        if (!m_timer.joinable())
        {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_stop = true;
        }
        m_cv.notify_one();
        m_timer.join();
    }

  private:
    struct Item
    {
        Callback fn;
        void *user;
    };
    rapidlink::FExternalThreadDispatch m_wake;
    std::mutex m_mutex;
    std::vector<Item> m_queue;
    std::thread m_timer;
    std::condition_variable m_cv;
    bool m_stop = false;
};
