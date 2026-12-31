#ifndef FTIMEHUB_SERVICE_H
#define FTIMEHUB_SERVICE_H

#include <asio.hpp>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include "thread-dispatch-service.h"

namespace rapidlink
{

    /** Runtime 统一时间服务：提供主线程回调定时器（子线程计时）与微秒级休眠 */
    class FTimehubService
    {
      public:
        typedef void (*FCallback)(void *userData);

        explicit FTimehubService(FThreadDispatchService *threadDispatchService = NULL);
        ~FTimehubService();

        /** 启动定时器线程 */
        void onInit();

        /** 停止定时器线程并取消全部未完成定时器 */
        void stop();

        /** 延迟 delayMs 毫秒后在主线程执行一次回调，返回定时器 ID（失败返回 0） */
        uint32_t setTimeout(FCallback callback, void *userData, uint32_t delayMs);

        /** 每隔 intervalMs 毫秒在主线程周期执行回调，返回定时器 ID（失败返回 0） */
        uint32_t setInterval(FCallback callback, void *userData, uint32_t intervalMs);

        /** 取消单次定时器 */
        void clearTimeout(uint32_t timerId);

        /** 取消周期定时器 */
        void clearInterval(uint32_t timerId);

        /** 高精度跨平台内核休眠（基于 nanotime，单位：微秒） */
        void sleep(uint64_t us);

      private:
        struct FTimer;

        uint32_t createTimer(bool repeat, FCallback callback, void *userData, uint32_t intervalMs);
        void armTimer(const std::shared_ptr<FTimer> &timer);
        void onTimerFired(const std::shared_ptr<FTimer> &timer);
        void cancelTimer(uint32_t timerId);

      private:
        FThreadDispatchService *m_threadDispatchService;
        std::atomic_bool m_accepting;
        asio::io_context m_ioContext;
        std::unique_ptr<asio::executor_work_guard<asio::io_context::executor_type>> m_workGuard;
        std::thread m_timerThread;
        std::mutex m_timersMutex;
        std::unordered_map<uint32_t, std::shared_ptr<FTimer>> m_timers;
        uint32_t m_nextTimerId;
    };
} // namespace rapidlink

#endif
