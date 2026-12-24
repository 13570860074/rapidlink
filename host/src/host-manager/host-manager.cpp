#include "host-manager.h"

namespace runtime
{
    FHostManager::FHostManager(
        const std::string &initialHostType,
        const std::string &initialDomain,
        const std::vector<uint8_t> &initialHostData)
        : m_runtimeHostService(new FRuntimeHostService(initialHostType, initialDomain, initialHostData))
    {
    }

    FHostManager::~FHostManager()
    {
        if (this->m_runtimeHostService != NULL)
        {
            delete this->m_runtimeHostService;
            this->m_runtimeHostService = NULL;
        }
    }

    void FHostManager::onInit()
    {
        if (this->m_runtimeHostService != NULL)
        {
            this->m_runtimeHostService->onInit();
        }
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
        return this->m_runtimeHostService != NULL ? this->m_runtimeHostService->hostType() : std::string();
    }

    void FHostManager::setHostType(const char *type)
    {
        if (this->m_runtimeHostService != NULL)
        {
            this->m_runtimeHostService->setHostType(type);
        }
    }

    std::string FHostManager::domain() const
    {
        return this->m_runtimeHostService != NULL ? this->m_runtimeHostService->domain() : std::string("default");
    }

    void FHostManager::setDomain(const char *domain)
    {
        if (this->m_runtimeHostService != NULL)
        {
            this->m_runtimeHostService->setDomain(domain);
        }
    }

    std::vector<uint8_t> FHostManager::hostData() const
    {
        return this->m_runtimeHostService != NULL ? this->m_runtimeHostService->hostData() : std::vector<uint8_t>();
    }

    bool FHostManager::setHostData(const uint8_t *data, uint32_t len)
    {
        return this->m_runtimeHostService != NULL && this->m_runtimeHostService->setHostData(data, len);
    }

    std::vector<rapidlink::HostRecord> FHostManager::listHosts() const
    {
        return this->m_runtimeHostService != NULL
                   ? this->m_runtimeHostService->listHosts()
                   : std::vector<rapidlink::HostRecord>();
    }

    std::string FHostManager::readHostsJson() const
    {
        return this->m_runtimeHostService != NULL
                   ? this->m_runtimeHostService->readHostsJson()
                   : std::string("{\"magic\":\"RAPIDLINK_V1\",\"domain\":\"default\",\"hosts\":[]}");
    }
} // namespace runtime
