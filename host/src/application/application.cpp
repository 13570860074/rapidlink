#include "application.h"

#include "connect-manager/connect-manager.h"
#include "event-manager/event-manager.h"
#include "host-manager/host-manager.h"
#include "script-manager/script-manager.h"
#include "system-manager/system-manager.h"
#include "task/task-manager.h"

namespace rapidlink
{
    FApplication *pApplication = nullptr;

    FApplication::FApplication() : FApplication(FThreadDispatchConfig()) {}

    FApplication::FApplication(const FThreadDispatchConfig &dispatchConfig)
        : m_systemManager(new FSystemManager(dispatchConfig)), m_eventManager(new FEventManager()),
          m_hostManager(new FHostManager()), m_scriptManager(new FScriptManager()), m_taskManager(new FTaskManager()),
          m_connectManager(new FConnectManager())
    {
    }

    FApplication::~FApplication()
    {
        /** 先停止连接线程，再解除对任务管理器的唤醒通知。 */
        this->m_connectManager.reset();
        if (auto *dispatch = this->m_systemManager->threadDispatchService())
        {
            dispatch->setWaitNotifier(nullptr);
        }
    }

    bool FApplication::onInit()
    {
        if (!this->m_systemManager->onInit())
        {
            return false;
        }
        this->m_eventManager->onInit();
        this->m_hostManager->onInit();
        this->m_scriptManager->onInit();
        this->m_taskManager->onInit();
        /** 在启动连接线程之前接好同步等待唤醒，派发服务无需依赖任务管理器。 */
        this->m_systemManager->threadDispatchService()->setWaitNotifier([this]() {
            if (this->m_taskManager->isInSyncWait())
            {
                this->m_taskManager->notifySyncWaiters();
            }
        });
        this->m_connectManager->onInit();
        return this->m_connectManager->port() > 0;
    }

    FConnectManager *FApplication::connectManager()
    {
        return this->m_connectManager.get();
    }
    FTaskManager *FApplication::taskManager()
    {
        return this->m_taskManager.get();
    }
    FSystemManager *FApplication::systemManager()
    {
        return this->m_systemManager.get();
    }
    FEventManager *FApplication::eventManager()
    {
        return this->m_eventManager.get();
    }
    FHostManager *FApplication::hostManager()
    {
        return this->m_hostManager.get();
    }
    FScriptManager *FApplication::scriptManager()
    {
        return this->m_scriptManager.get();
    }
} // namespace rapidlink
