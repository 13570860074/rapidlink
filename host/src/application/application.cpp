#include "application.h"

namespace runtime
{
	FApplication *pApplication = NULL;

	FApplication::FApplication(const FThreadDispatchConfig &dispatchConfig)
		: m_systemManager(NULL),
		  m_eventManager(NULL),
		  m_hostManager(NULL),
		  m_scriptManager(NULL),
		  m_taskManager(NULL),
		  m_connectManager(NULL)
	{
		try
		{
			this->m_systemManager = new FSystemManager(dispatchConfig);
			this->m_eventManager = new FEventManager();
			this->m_hostManager = new FHostManager();
			this->m_scriptManager = new FScriptManager();
			this->m_taskManager = new FTaskManager();
			this->m_connectManager = new FConnectManager();
		}
		catch (...)
		{
			delete this->m_connectManager;
			delete this->m_taskManager;
			delete this->m_scriptManager;
			delete this->m_hostManager;
			delete this->m_eventManager;
			delete this->m_systemManager;
			throw;
		}
	}

	FApplication::~FApplication()
	{
		delete this->m_connectManager;
		this->m_connectManager = NULL;

		delete this->m_taskManager;
		this->m_taskManager = NULL;

		delete this->m_scriptManager;
		this->m_scriptManager = NULL;

		delete this->m_hostManager;
		this->m_hostManager = NULL;

		delete this->m_eventManager;
		this->m_eventManager = NULL;

		delete this->m_systemManager;
		this->m_systemManager = NULL;
	}

	void FApplication::onInit()
	{
		this->m_systemManager->onInit();
		this->m_eventManager->onInit();
		this->m_hostManager->onInit();
		this->m_scriptManager->onInit();
		this->m_taskManager->onInit();
		this->m_connectManager->onInit();
	}

	FConnectManager *FApplication::connectManager() { return this->m_connectManager; }
	FTaskManager *FApplication::taskManager() { return this->m_taskManager; }
	FSystemManager *FApplication::systemManager() { return this->m_systemManager; }
	FEventManager *FApplication::eventManager() { return this->m_eventManager; }
	FHostManager *FApplication::hostManager() { return this->m_hostManager; }
	FScriptManager *FApplication::scriptManager() { return this->m_scriptManager; }
} // namespace runtime
