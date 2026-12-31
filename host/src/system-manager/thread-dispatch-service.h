#ifndef FTHREAD_DISPATCH_SERVICE_H
#define FTHREAD_DISPATCH_SERVICE_H

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include "runtime-sdk.h"
#include "dispatch/thread-dispatch.h"

namespace rapidlink
{

    /** 主线程事件循环派发模式（内部实现用） */
    enum class EDispatchMode : uint32_t
    {
        /** 接入平台原生主循环自动派发（Windows HWND_MESSAGE / macOS CFRunLoop） */
        Platform = 0,
        /** 外部主循环托管：后台有任务时触发 onWakeup，由宿主主线程调用 runtime_poll() 排空 */
        External = 1
    };

    /** 主线程派发配置（实例级，彻底无全局静态状态） */
    struct FThreadDispatchConfig
    {
        EDispatchMode mode = EDispatchMode::Platform;
        runtime_wakeup_callback_t onWakeup = NULL;
        void *wakeupUserData = NULL;
    };

    /** Runtime 统一的主线程任务投递服务 */
    class FThreadDispatchService
    {
      public:
        typedef void (*FCallback)(void *userData);

        explicit FThreadDispatchService(const FThreadDispatchConfig &config = FThreadDispatchConfig());
        ~FThreadDispatchService();

        /** 在初始化主线程启动派发服务 */
        bool onInit();

        /** 在初始化主线程停止派发服务 */
        void stop();

        /** 标记停止接受新任务并中断当前 process() 循环（供延迟销毁使用） */
        void stopAccepting() { this->m_accepting.store(false); }

        /** 当前派发模式 */
        EDispatchMode mode() const;

        /** 注册内部等待唤醒通知。与入队操作串行执行，回调只可发信号，不可重入派发器。 */
        void setWaitNotifier(std::function<void()> notify);

        /** 投递主线程任务 */
        bool post(std::function<void()> task);
        bool post(FCallback callback, void *userData);

        /** 【EXTERNAL 模式】在主线程非阻塞排空一次任务队列（返回是否消费了任务） */
        bool pollExternal();

        /** 在主线程排空当前待处理任务队列 */
        bool process();

      private:
        FThreadDispatchConfig m_config;
        std::atomic_bool m_accepting;
        std::thread::id m_ownerThread;
        std::unique_ptr<FThreadDispatch> m_dispatch;

        std::mutex m_tasksMutex;
        std::function<void()> m_waitNotifier;
        std::vector<std::function<void()>> m_tasks;
    };
} // namespace rapidlink

#endif
