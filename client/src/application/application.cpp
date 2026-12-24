#include "application.h"

#include "host-manager/host-manager.h"
#include "application/manager.h"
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
}

Application::Application()
{
	this->m_systemManager = nullptr;
	this->m_eventManager = nullptr;
	this->m_taskManager = nullptr;
	this->m_connectManager = nullptr;
	this->m_hostManager = nullptr;
	this->m_initialized = false;
}

/** 按反向依赖顺序释放各 Manager（先停连接与后台线程，再释放任务与事件系统） */
Application::~Application()
{
	delete this->m_hostManager;
	this->m_hostManager = nullptr;

	delete this->m_connectManager;
	this->m_connectManager = nullptr;

	delete this->m_taskManager;
	this->m_taskManager = nullptr;

	delete this->m_eventManager;
	this->m_eventManager = nullptr;

	if (this->m_systemManager != nullptr)
	{
		this->m_systemManager->stop();
		delete this->m_systemManager;
		this->m_systemManager = nullptr;
	}

	if (Application::s_instance == this)
	{
		Application::s_instance = nullptr;
	}
}

/** 绑定 libuv 主循环并按依赖顺序初始化全部 Manager */
void Application::onInit(uv_loop_t *loop)
{
	if (this->m_initialized == true || loop == nullptr)
	{
		return;
	}

	this->m_systemManager = new SystemManager(loop);
	this->m_eventManager = new EventManager();
	this->m_taskManager = new TaskManager();
	this->m_connectManager = new ConnectManager();
	this->m_hostManager = new HostManager();

	for (FManager *manager : FManager::m_managers)
	{
		manager->onInit();
	}
	this->m_initialized = true;
}

/** 系统管理器 */
SystemManager *Application::systemManager()
{
	return this->m_systemManager;
}

/** 事件管理器 */
EventManager *Application::eventManager()
{
	return this->m_eventManager;
}

/** 任务管理器 */
TaskManager *Application::taskManager()
{
	return this->m_taskManager;
}

/** 连接管理器 */
ConnectManager *Application::connectManager()
{
	return this->m_connectManager;
}

/** 宿主管理器 */
HostManager *Application::hostManager()
{
	return this->m_hostManager;
}
