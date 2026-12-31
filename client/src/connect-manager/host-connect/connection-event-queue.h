#ifndef RAPIDLINK_CONNECTION_EVENT_QUEUE_H
#define RAPIDLINK_CONNECTION_EVENT_QUEUE_H

#include <atomic>
#include <cstddef>
#include <deque>
#include <mutex>
#include <utility>

/** 多个 WebSocket 线程入队，唯一的主线程按批转交。直通路径只能在所有前序消息交付后开启。 */
template <class Event>
class ConnectionEventQueue
{
  public:
    void start() { m_state.store(State::Idle, std::memory_order_release); }

    void stop()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state.store(State::Stopped, std::memory_order_release);
        m_events.clear();
    }

    bool accepting() const { return m_state.load(std::memory_order_acquire) != State::Stopped; }
    bool canDispatchDirectly() const { return m_state.load(std::memory_order_acquire) == State::Idle; }

    bool push(Event &&event)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!accepting())
        {
            return false;
        }
        m_events.push_back(std::move(event));
        m_state.store(State::Pending, std::memory_order_release);
        return true;
    }

    /** 转交期间不持锁，也不清除 Pending。并发入队的新消息由下一次 poll 处理。 */
    template <class Deliver>
    size_t drainBatch(Deliver deliver)
    {
        if (m_state.load(std::memory_order_acquire) != State::Pending)
        {
            return 0U;
        }
        std::deque<Event> batch;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            batch.swap(m_events);
        }
        for (auto &event : batch)
        {
            deliver(std::move(event));
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_events.empty() && accepting())
            {
                m_state.store(State::Idle, std::memory_order_release);
            }
        }
        return batch.size();
    }

  private:
    enum class State
    {
        Stopped,
        Idle,
        Pending
    };
    std::atomic<State> m_state{State::Stopped};
    std::mutex m_mutex;
    std::deque<Event> m_events;
};

#endif
