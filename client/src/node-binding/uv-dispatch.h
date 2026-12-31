#ifndef RAPIDLINK_CLIENT_THREAD_DISPATCH_SERVICE_H
#define RAPIDLINK_CLIENT_THREAD_DISPATCH_SERVICE_H

#include <uv.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

/**
 * Node 主线程跨线程调度服务（对标 runtime 的 FThreadDispatchService）。
 *
 * 1. 提供线程安全的 post()，通过单个 uv_async_t 将工作线程任务投递到 libuv 主线程执行；
 * 2. 提供单一轻量按需巡检定时器（startTimer / stopTimer），仅在连接握手期间检测超时。
 */
class ThreadDispatchService
{
  public:
    /** 主线程调度回调签名 */
    using Callback = void (*)(void *userData);

    ThreadDispatchService();
    ~ThreadDispatchService();

    ThreadDispatchService(const ThreadDispatchService &) = delete;
    ThreadDispatchService &operator=(const ThreadDispatchService &) = delete;

    /** 绑定 Node 主线程 libuv 事件循环并开始接受调度 */
    bool start(uv_loop_t *loop);

    /** 停止并异步关闭 libuv 句柄，拒绝后续调度请求 */
    void stop();

    /** 在事件循环所属线程退出前调用一次，等待本线程已提交的句柄关闭回调全部执行。 */
    static void afterPendingCloses(Callback callback, void *userData);

    /** 线程安全投递回调到 Node 主线程执行（相同 callback + userData 自动合并去重） */
    void post(Callback callback, void *userData);

    /** 启动或更新单一主线程巡检定时器（仅在主线程调用） */
    void startTimer(Callback callback, void *userData, uint32_t intervalMs);

    /** 停止并异步释放主线程巡检定时器（仅在主线程调用） */
    void stopTimer();

    /** 增加一次事件循环保活引用，防止存在未完成异步握手时 Node 提前退出（仅在主线程调用） */
    void ref();

    /** 释放一次事件循环保活引用，归零后恢复 unref 允许 Node 空闲退出（仅在主线程调用） */
    void unref();

  private:
    /** 待执行的主线程回调条目 */
    struct PostItem
    {
        Callback callback = nullptr;
        void *userData = nullptr;
    };

    /** uv_async_t 托管状态（句柄异步关闭完成后自行释放） */
    struct AsyncState
    {
        ThreadDispatchService *service = nullptr;
        uv_async_t handle{};
    };

    /** uv_timer_t 托管状态（句柄异步关闭完成后自行释放） */
    struct TimerState
    {
        ThreadDispatchService *service = nullptr;
        uv_timer_t handle{};
        Callback callback = nullptr;
        void *userData = nullptr;
    };

    /** libuv 异步唤醒回调：批量消费 m_pending */
    static void onAsync(uv_async_t *handle);

    /** libuv 巡检定时器回调 */
    static void onTimer(uv_timer_t *handle);

    /** uv_async_t 关闭完成回调 */
    static void onAsyncClosed(uv_handle_t *handle);

    /** uv_timer_t 关闭完成回调 */
    static void onTimerClosed(uv_handle_t *handle);

    /** Node 主线程 libuv 事件循环（不拥有生命周期） */
    uv_loop_t *m_loop = nullptr;

    /** 服务是否处于运行态（供跨线程无锁快速判断） */
    std::atomic_bool m_running{false};

    /** 保护 m_async 与待执行队列 m_pending */
    std::mutex m_mutex;
    AsyncState *m_async = nullptr;
    std::vector<PostItem> m_pending;

    /** 单一按需巡检定时器（仅在主线程访问） */
    TimerState *m_timer = nullptr;

    /** 主线程事件循环保活引用计数（仅在主线程访问） */
    uint32_t m_refCount = 0U;
};

#endif
