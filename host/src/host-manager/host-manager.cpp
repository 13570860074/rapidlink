#include "host-manager.h"

namespace runtime
{
    FHostManager::FHostManager()
        : m_runtimeHostService(new FRuntimeHostService())
    {
    }

    FHostManager::~FHostManager()
    {
        delete this->m_runtimeHostService;
        this->m_runtimeHostService = NULL;
    }

    void FHostManager::onInit()
    {
        this->m_runtimeHostService->onInit();
    }

    FRuntimeHostService *FHostManager::runtimeHostService()
    {
        return this->m_runtimeHostService;
    }

    const FRuntimeHostService *FHostManager::runtimeHostService() const
    {
        return this->m_runtimeHostService;
    }

    std::string FHostManager::hostType() const
    {
        return this->m_runtimeHostService->hostType();
    }

    void FHostManager::setHostType(const char *type)
    {
        this->m_runtimeHostService->setHostType(type);
    }

    std::vector<uint8_t> FHostManager::hostData() const
    {
        return this->m_runtimeHostService->hostData();
    }

    bool FHostManager::setHostData(const uint8_t *data, uint32_t len)
    {
        return this->m_runtimeHostService->setHostData(data, len);
    }

    std::vector<rapidlink::HostRecord> FHostManager::listHosts() const
    {
        return this->m_runtimeHostService->listHosts();
    }

    std::string FHostManager::readHostsJson() const
    {
        return this->m_runtimeHostService->readHostsJson();
    }
} // namespace runtime
