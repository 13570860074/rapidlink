#include "application.h"

namespace runtime
{
	FApplication *pApplication = NULL;

	FApplication::FApplication(
		const FThreadDispatchConfig &dispatchConfig,
		const std::string &initialHostType,
		const std::string &initialDomain,
		const std::vector<uint8_t> &initialHostData)
		: m_dispatchConfig(dispatchConfig),
		  m_initialHostType(initialHostType),
		  m_initialDomain(initialDomain),
		  m_initialHostData(initialHostData),
		  m_systemManager(NULL),
		  m_eventManager(NULL),
		  m_hostManager(NULL),
		  m_scriptManager(NULL),
		  m_taskManager(NULL),
		  m_connectManager(NULL)
	{
	}

	FApplication::~FApplication()
	{
		if (this->m_connectManager != NULL)
		{
			delete this->m_connectManager;
			this->m_connectManager = NULL;
		}
		if (this->m_taskManager != NULL)
		{
			delete this->m_taskManager;
			this->m_taskManager = NULL;
		}
		if (this->m_scriptManager != NULL)
		{
			delete this->m_scriptManager;
			this->m_scriptManager = NULL;
		}
		if (this->m_hostManager != NULL)
		{
			delete this->m_hostManager;
			this->m_hostManager = NULL;
		}
		if (this->m_eventManager != NULL)
		{
			delete this->m_eventManager;
			this->m_eventManager = NULL;
		}
		if (this->m_systemManager != NULL)
		{
			delete this->m_systemManager;
			this->m_systemManager = NULL;
		}
	}

	void FApplication::onInit()
	{
		this->m_systemManager = new FSystemManager(this->m_dispatchConfig);
		this->m_systemManager->onInit();

		this->m_eventManager = new FEventManager();
		this->m_eventManager->onInit();

		this->m_hostManager = new FHostManager(
			this->m_initialHostType, this->m_initialDomain, this->m_initialHostData);
		this->m_hostManager->onInit();

		this->m_scriptManager = new FScriptManager();
		this->m_scriptManager->onInit();

		this->m_taskManager = new FTaskManager();
		this->m_taskManager->onInit();

		this->m_connectManager = new FConnectManager();
		this->m_connectManager->onInit();
	}

	FConnectManager *FApplication::connectManager() { return this->m_connectManager; }
	FTaskManager *FApplication::taskManager() { return this->m_taskManager; }
	FSystemManager *FApplication::systemManager() { return this->m_systemManager; }
	FEventManager *FApplication::eventManager() { return this->m_eventManager; }
	FHostManager *FApplication::hostManager() { return this->m_hostManager; }
	FScriptManager *FApplication::scriptManager() { return this->m_scriptManager; }
} // namespace runtime
