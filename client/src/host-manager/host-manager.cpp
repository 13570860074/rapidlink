#include "host-manager.h"

HostManager::HostManager()
	: FManager(), m_runtimeHostService(new RuntimeHostService())
{
}

HostManager::~HostManager()
{
	delete this->m_runtimeHostService;
	this->m_runtimeHostService = nullptr;
}

std::string HostManager::runHostAppsString(const std::string &domain) const
{
	if (this->m_runtimeHostService == nullptr)
	{
		return "{\"magic\":\"RAPIDLINK_V1\",\"domain\":\"default\",\"hosts\":[]}";
	}
	return this->m_runtimeHostService->readHostsJson(domain);
}
