#include "application.h"

#include "host-manager/host-manager.h"
#include "connect-manager/connect-manager.h"
#include "event-manager/event-manager.h"
#include "system-manager/system-manager.h"
#include "task-manager/task-manager.h"

Application *Application::s_instance = nullptr;

/** 获取全局唯一 Application 实例 */
Application *Application::instance()
{
	if (Application::s_instance == nullptr)
	{
		Application::s_instance = new Application();
	}
	return Application::s_instance;
}

/** 销毁全局唯一 Application 实例 */
void Application::destroy()
{
	delete Application::s_instance;
	Application::s_instance = nullptr;
}

Application::Application() = default;
Application::~Application() = default;

/** 绑定 libuv 主循环并按依赖顺序初始化全部 Manager */
void Application::onInit(uv_loop_t *loop)
{
	if (this->m_initialized == true || loop == nullptr)
	{
		return;
	}

	this->m_systemManager.reset(new SystemManager(loop));
	this->m_eventManager.reset(new EventManager());
	this->m_taskManager.reset(new TaskManager());
	TaskManager *tasks = this->m_taskManager.get();
	this->m_connectManager.reset(new ConnectManager({
		[tasks]() { return tasks->isWaitingSync(); },
		[tasks]() { tasks->flushPending(); },
	}));
	this->m_hostManager.reset(new HostManager());

	this->m_systemManager->onInit();
	this->m_taskManager->onInit();
	this->m_connectManager->onInit();
	this->m_initialized = true;
}

/** 系统管理器 */
SystemManager *Application::systemManager()
{
	return this->m_systemManager.get();
}

/** 事件管理器 */
EventManager *Application::eventManager()
{
	return this->m_eventManager.get();
}

/** 任务管理器 */
TaskManager *Application::taskManager()
{
	return this->m_taskManager.get();
}

/** 连接管理器 */
ConnectManager *Application::connectManager()
{
	return this->m_connectManager.get();
}

/** 宿主管理器 */
HostManager *Application::hostManager()
{
	return this->m_hostManager.get();
}
