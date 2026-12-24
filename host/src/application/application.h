#ifndef FAPPMODULE_H
#define FAPPMODULE_H

#include "connect-manager/connect-manager.h"
#include "event-manager/event-manager.h"
#include "host-manager/host-manager.h"
#include "script-manager/script-manager.h"
#include "system-manager/system-manager.h"
#include "task-manager/task-manager.h"
#include <cstdint>
#include <string>
#include <vector>

namespace runtime
{
	/** Runtime 宿主应用根容器（按确定性拓扑顺序初始化与逆序析构全部核心子系统） */
	class FApplication
	{
	public:
		explicit FApplication(
			const FThreadDispatchConfig &dispatchConfig = FThreadDispatchConfig(),
			const std::string &initialHostType = std::string(),
			const std::string &initialDomain = std::string("default"),
			const std::vector<uint8_t> &initialHostData = std::vector<uint8_t>());
		~FApplication();

		FApplication(const FApplication &) = delete;
		FApplication &operator=(const FApplication &) = delete;

		void onInit();

		FConnectManager *connectManager();
		FTaskManager *taskManager();
		FSystemManager *systemManager();
		FEventManager *eventManager();
		FHostManager *hostManager();
		FScriptManager *scriptManager();

	private:
		FThreadDispatchConfig m_dispatchConfig;
		std::string m_initialHostType;
		std::string m_initialDomain;
		std::vector<uint8_t> m_initialHostData;
		FSystemManager *m_systemManager;
		FEventManager *m_eventManager;
		FHostManager *m_hostManager;
		FScriptManager *m_scriptManager;
		FTaskManager *m_taskManager;
		FConnectManager *m_connectManager;
	};

	extern FApplication *pApplication;
} // namespace runtime

#endif
