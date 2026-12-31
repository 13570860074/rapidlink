#ifndef FAPPMODULE_H
#define FAPPMODULE_H

#include <memory>

namespace rapidlink
{
    struct FThreadDispatchConfig;
    class FSystemManager;
    class FEventManager;
    class FHostManager;
    class FScriptManager;
    class FTaskManager;
    class FConnectManager;

    class FApplication
    {
      public:
        FApplication();
        explicit FApplication(const FThreadDispatchConfig &dispatchConfig);
        ~FApplication();

        FApplication(const FApplication &) = delete;
        FApplication &operator=(const FApplication &) = delete;

        bool onInit();

        FConnectManager *connectManager();
        FTaskManager *taskManager();
        FSystemManager *systemManager();
        FEventManager *eventManager();
        FHostManager *hostManager();
        FScriptManager *scriptManager();

      private:
        /** 依赖方声明在后，销毁时先释放连接，再释放任务与底层服务。 */
        std::unique_ptr<FSystemManager> m_systemManager;
        std::unique_ptr<FEventManager> m_eventManager;
        std::unique_ptr<FHostManager> m_hostManager;
        std::unique_ptr<FScriptManager> m_scriptManager;
        std::unique_ptr<FTaskManager> m_taskManager;
        std::unique_ptr<FConnectManager> m_connectManager;
    };

    extern FApplication *pApplication;
} // namespace rapidlink

#endif
