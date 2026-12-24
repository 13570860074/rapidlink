#include "system-manager.h"

SystemManager::SystemManager(uv_loop_t *loop)
	: FManager(), m_loop(loop)
{
}

SystemManager::~SystemManager()
{
	this->stop();
}

void SystemManager::onInit()
{
	if (this->m_threadDispatchService != nullptr)
	{
		return;
	}
	this->m_threadDispatchService = std::make_unique<ThreadDispatchService>();
	if (this->m_loop != nullptr)
	{
		this->m_threadDispatchService->start(this->m_loop);
	}
}

void SystemManager::stop()
{
	if (this->m_threadDispatchService != nullptr)
	{
		this->m_threadDispatchService->stop();
	}
}

ThreadDispatchService *SystemManager::threadDispatchService()
{
	return this->m_threadDispatchService.get();
}
