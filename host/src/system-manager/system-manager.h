#ifndef FSYSTEM_MANAGER_H
#define FSYSTEM_MANAGER_H

#include <memory>
#include "thread-dispatch-service.h"
#ifndef __EMSCRIPTEN__
#include "timehub-service.h"
#endif

namespace rapidlink
{

    /** 系统管理器 */
    class FSystemManager
    {
      public:
        explicit FSystemManager(const FThreadDispatchConfig &dispatchConfig = FThreadDispatchConfig());
        ~FSystemManager();

        FSystemManager(const FSystemManager &) = delete;
        FSystemManager &operator=(const FSystemManager &) = delete;

        /** 初始化系统服务 */
        bool onInit();

        /** 主线程投递服务 */
        FThreadDispatchService *threadDispatchService();

#ifndef __EMSCRIPTEN__
        /** 定时器服务 */
        FTimehubService *timehubService();
#endif

      private:
        FThreadDispatchConfig m_dispatchConfig;
        /** 析构时先停止定时器，再释放队列对定时器的引用 */
        std::unique_ptr<FThreadDispatchService> m_threadDispatchService;
#ifndef __EMSCRIPTEN__
        std::unique_ptr<FTimehubService> m_timehubService;
#endif
    };
} // namespace rapidlink

#endif
