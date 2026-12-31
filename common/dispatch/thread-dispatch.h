#ifndef FTHREAD_DISPATCH_H
#define FTHREAD_DISPATCH_H

#include <functional>

namespace rapidlink
{

    /** 跨线程唤醒主线程并执行排空回调的抽象派发器接口 */
    class FThreadDispatch
    {
      public:
        virtual ~FThreadDispatch() = default;

        /** 启动派发器并绑定主线程排空处理函数 */
        virtual bool start(std::function<void()> handler) = 0;
        /** 停止派发器并释放底层系统资源 */
        virtual void stop() = 0;
        /** 线程安全地请求唤醒主线程执行 handler */
        virtual void wakeup() = 0;
    };
} // namespace rapidlink

#endif
