#ifndef RAPIDLINK_CLIENT_SYSTEM_MANAGER_H
#define RAPIDLINK_CLIENT_SYSTEM_MANAGER_H

#include "application/manager.h"
#include "thread-dispatch-service.h"

#include <memory>

/** Native 系统管理器（对标 runtime 的 FSystemManager），统一管理底层系统服务 */
class SystemManager : public FManager
{
public:
	explicit SystemManager(uv_loop_t *loop = nullptr);
	~SystemManager() override;

	SystemManager(const SystemManager &) = delete;
	SystemManager &operator=(const SystemManager &) = delete;

	/** 初始化并启动系统服务 */
	void onInit() override;

	/** 停止全部系统服务 */
	void stop();

	/** 获取 Node 主线程定时器与调度服务 */
	ThreadDispatchService *threadDispatchService();

private:
	/** Node 主线程 libuv 事件循环（不拥有生命周期） */
	uv_loop_t *m_loop;

	/** 主线程调度与定时器服务 */
	std::unique_ptr<ThreadDispatchService> m_threadDispatchService;
};

#endif
