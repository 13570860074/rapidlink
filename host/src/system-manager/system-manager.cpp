#include "system-manager.h"

namespace rapidlink
{

	FSystemManager::FSystemManager(const FThreadDispatchConfig &dispatchConfig)
		: m_dispatchConfig(dispatchConfig)
	{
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
