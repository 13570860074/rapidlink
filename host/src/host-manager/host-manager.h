#ifndef FHOST_MANAGER_H
#define FHOST_MANAGER_H

#include "runtime-host-service.h"
#include <cstdint>
#include <string>
#include <vector>

namespace runtime
{
    /** 宿主领域管理器（纯容器层，具体宿主注册与发现业务由 FRuntimeHostService 承载） */
    class FHostManager
    {
    public:
        FHostManager(
            const std::string &initialHostType = std::string(),
            const std::string &initialDomain = std::string("default"),
            const std::vector<uint8_t> &initialHostData = std::vector<uint8_t>());
        ~FHostManager();

        FHostManager(const FHostManager &) = delete;
        FHostManager &operator=(const FHostManager &) = delete;

        void onInit();

        FRuntimeHostService *runtimeHostService();
        const FRuntimeHostService *runtimeHostService() const;

        std::string hostType() const;
        void setHostType(const char *type);

        std::string domain() const;
        void setDomain(const char *domain);

        std::vector<uint8_t> hostData() const;
        bool setHostData(const uint8_t *data, uint32_t len);

        std::vector<rapidlink::HostRecord> listHosts() const;
        std::string readHostsJson() const;

    private:
        FRuntimeHostService *m_runtimeHostService;
    };
} // namespace runtime

#endif
