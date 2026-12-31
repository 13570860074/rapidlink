#include "timehub-service.h"
#define NANOTIME_IMPLEMENTATION
#include "nanotime.h"
#include <chrono>
#include <stdexcept>

namespace rapidlink
{

    /** 单个定时器的运行时状态 */
    struct FTimehubService::FTimer
    {
        FTimer(asio::io_context &ioContext, bool repeat, uint32_t intervalMs, FCallback callback, void *userData)
            : timer(ioContext), repeat(repeat), intervalMs(intervalMs), callback(callback), userData(userData)
        {
        }

        asio::steady_timer timer;
        uint32_t id = 0U;
        bool repeat;
        uint32_t intervalMs;
        FCallback callback;
        void *userData;
        std::atomic_bool active{true};
        std::atomic_bool pending{false};
    };

    FTimehubService::FTimehubService(FThreadDispatchService *threadDispatchService)
        : m_threadDispatchService(threadDispatchService), m_accepting(false), m_nextTimerId(1U)
    {
    }

    FTimehubService::~FTimehubService()
    {
        this->stop();
    }

    void FTimehubService::onInit()
    {
        if (this->m_accepting.load())
        {
            return;
        }
        if (this->m_threadDispatchService == NULL)
        {
            throw std::runtime_error("Failed to start the timehub service");
        }

        this->m_ioContext.restart();
        this->m_workGuard.reset(
            new asio::executor_work_guard<asio::io_context::executor_type>(this->m_ioContext.get_executor()));
        this->m_accepting.store(true);
        try
        {
            this->m_timerThread = std::thread([this]() {
                try
                {
                    this->m_ioContext.run();
                }
                catch (...)
                {
                }
            });
        }
        catch (...)
        {
            this->m_accepting.store(false);
            this->m_workGuard.reset();
            throw std::runtime_error("Failed to start the timehub service");
        }
    }

    void FTimehubService::stop()
    {
        this->m_accepting.store(false);

        {
            std::lock_guard<std::mutex> lock(this->m_timersMutex);
            for (auto &entry : this->m_timers)
            {
                entry.second->active.store(false);
                asio::error_code ignored;
                entry.second->timer.cancel(ignored);
            }
            this->m_timers.clear();
        }

        this->m_workGuard.reset();
        this->m_ioContext.stop();
        if (this->m_timerThread.joinable() && this->m_timerThread.get_id() != std::this_thread::get_id())
        {
            this->m_timerThread.join();
        }
    }

    uint32_t FTimehubService::setTimeout(FCallback callback, void *userData, uint32_t delayMs)
    {
        return this->createTimer(false, callback, userData, delayMs);
    }

    uint32_t FTimehubService::setInterval(FCallback callback, void *userData, uint32_t intervalMs)
    {
        return intervalMs == 0U ? 0U : this->createTimer(true, callback, userData, intervalMs);
    }

    void FTimehubService::clearTimeout(uint32_t timerId)
    {
        this->cancelTimer(timerId);
    }

    void FTimehubService::clearInterval(uint32_t timerId)
    {
        this->cancelTimer(timerId);
    }

    void FTimehubService::sleep(uint64_t us)
    {
        if (us == 0U)
        {
            return;
        }
        nanotime_sleep(us * UINT64_C(1000));
    }

    uint32_t FTimehubService::createTimer(bool repeat, FCallback callback, void *userData, uint32_t intervalMs)
    {
        if (callback == NULL || !this->m_accepting.load())
        {
            return 0U;
        }

        uint32_t id = 0U;
        try
        {
            auto timer = std::make_shared<FTimer>(this->m_ioContext, repeat, intervalMs, callback, userData);
            {
                std::lock_guard<std::mutex> lock(this->m_timersMutex);
                if (!this->m_accepting.load())
                {
                    return 0U;
                }
                do
                {
                    id = this->m_nextTimerId++;
                    if (this->m_nextTimerId == 0U)
                    {
                        this->m_nextTimerId = 1U;
                    }
                } while (id == 0U || this->m_timers.count(id) > 0U);
                timer->id = id;
                this->m_timers.emplace(id, timer);
            }
            this->armTimer(timer);
            return id;
        }
        catch (...)
        {
            this->cancelTimer(id);
            return 0U;
        }
    }

    void FTimehubService::armTimer(const std::shared_ptr<FTimer> &timer)
    {
        std::lock_guard<std::mutex> lock(this->m_timersMutex);
        if (!this->m_accepting.load() || !timer || !timer->active.load())
        {
            return;
        }

        std::weak_ptr<FTimer> weakTimer = timer;
        timer->timer.expires_after(std::chrono::milliseconds(timer->intervalMs));
        timer->timer.async_wait([this, weakTimer](const asio::error_code &error) {
            if (error)
            {
                return;
            }
            if (auto locked = weakTimer.lock())
            {
                this->onTimerFired(locked);
            }
        });
    }

    void FTimehubService::onTimerFired(const std::shared_ptr<FTimer> &timer)
    {
        if (!timer->active.load())
        {
            return;
        }

        if (timer->repeat && timer->pending.exchange(true))
        {
            this->armTimer(timer);
            return;
        }

        const bool posted = this->m_threadDispatchService->post([this, timer]() {
            if (timer->active.load())
            {
                if (!timer->repeat)
                {
                    this->cancelTimer(timer->id);
                }
                try
                {
                    timer->callback(timer->userData);
                }
                catch (...)
                {
                }
            }
            if (timer->repeat)
            {
                timer->pending.store(false);
            }
        });

        if (!posted)
        {
            if (timer->repeat)
            {
                timer->pending.store(false);
            }
            else
            {
                this->cancelTimer(timer->id);
            }
        }
        if (timer->repeat)
        {
            this->armTimer(timer);
        }
    }

    void FTimehubService::cancelTimer(uint32_t timerId)
    {
        if (timerId == 0U)
        {
            return;
        }

        std::lock_guard<std::mutex> lock(this->m_timersMutex);
        auto it = this->m_timers.find(timerId);
        if (it == this->m_timers.end())
        {
            return;
        }
        it->second->active.store(false);
        asio::error_code ignored;
        it->second->timer.cancel(ignored);
        this->m_timers.erase(it);
    }
} // namespace rapidlink
