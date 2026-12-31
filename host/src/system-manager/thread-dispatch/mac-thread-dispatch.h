#ifndef FMAC_THREAD_DISPATCH_H
#define FMAC_THREAD_DISPATCH_H

#ifdef __APPLE__

#include <memory>
#include "dispatch/thread-dispatch.h"

namespace rapidlink
{

    /** macOS 主线程任务派发器（基于可注销的 CFRunLoopSource） */
    class FMacThreadDispatch : public FThreadDispatch
    {
      public:
        FMacThreadDispatch();
        ~FMacThreadDispatch() override;

        bool start(std::function<void()> handler) override;
        void stop() override;
        void wakeup() override;

      private:
        struct FState;
        std::unique_ptr<FState> m_state;

        static void invoke(void *context);
    };
} // namespace rapidlink

#endif

#endif
