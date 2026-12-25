#ifndef RAPIDLINK_CLIENT_RUNTIME_HOST_SERVICE_H
#define RAPIDLINK_CLIENT_RUNTIME_HOST_SERVICE_H

#include <string>

/** 本机在线宿主本地锁文件只读发现服务（自动跳过并清理已崩溃进程残留文件） */
class RuntimeHostService
{
public:
	RuntimeHostService() = default;
	~RuntimeHostService() = default;

	RuntimeHostService(const RuntimeHostService &) = delete;
	RuntimeHostService &operator=(const RuntimeHostService &) = delete;

	/** 读取指定隔离域下的在线宿主 JSON 字符串 */
	std::string readHostsJson(const std::string &domain = "default") const;
};

#endif
