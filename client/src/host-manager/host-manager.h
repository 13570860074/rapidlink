#ifndef RAPIDLINK_CLIENT_HOST_MANAGER_H
#define RAPIDLINK_CLIENT_HOST_MANAGER_H

#include "application/manager.h"
#include "runtime-host-service.h"

#include <string>

/**
 * 宿主发现领域管理器（具体宿主发现逻辑由 RuntimeHostService 承载）。
 */
class HostManager : public FManager
{
public:
	HostManager();
	~HostManager();

	HostManager(const HostManager &) = delete;
	HostManager &operator=(const HostManager &) = delete;

	RuntimeHostService *runtimeHostService() { return this->m_runtimeHostService; }
	const RuntimeHostService *runtimeHostService() const { return this->m_runtimeHostService; }

	/** 从本地文件锁宿主表只读获取指定隔离域下的在线宿主 JSON 字符串 */
	std::string runHostAppsString(const std::string &domain = "default") const;

private:
	RuntimeHostService *m_runtimeHostService;
};

#endif
