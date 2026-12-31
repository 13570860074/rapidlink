#include "system-manager.h"

namespace rapidlink
{

    FSystemManager::FSystemManager(const FThreadDispatchConfig &dispatchConfig) : m_dispatchConfig(dispatchConfig) {}

    FSystemManager::~FSystemManager()
    {
#ifndef __EMSCRIPTEN__
        if (this->m_timehubService)
        {
            this->m_timehubService->stop();
        }
#endif
        // 队列中的闭包仍可能持有 steady_timer，须在 timehub 的 io_context 析构前释放。
        this->m_threadDispatchService.reset();
    }

    bool FSystemManager::onInit()
    {
        this->m_threadDispatchService.reset(new FThreadDispatchService(this->m_dispatchConfig));
        if (!this->m_threadDispatchService->onInit())
        {
            return false;
        }

#ifndef __EMSCRIPTEN__
        this->m_timehubService.reset(new FTimehubService(this->m_threadDispatchService.get()));
        this->m_timehubService->onInit();
#endif
        return true;
    }

    FThreadDispatchService *FSystemManager::threadDispatchService()
    {
        return this->m_threadDispatchService.get();
    }

#ifndef __EMSCRIPTEN__
    FTimehubService *FSystemManager::timehubService()
    {
        return this->m_timehubService.get();
    }
#endif
} // namespace rapidlink
