#ifndef RAPIDLINK_CLIENT_APPLICATION_H
#define RAPIDLINK_CLIENT_APPLICATION_H

#include <memory>

class HostManager;
class ConnectManager;
class EventManager;
class SystemManager;
#ifdef RAPIDLINK_CLIENT_NODE
class TaskManager;
#else
namespace rapidlink
{
    class FTaskManager;
}
using TaskManager = rapidlink::FTaskManager;
#endif

/**
 * Native 核心应用上下文（对标 runtime 的 FApplication）。
 *
 * 统一管理所有 Manager 的构造、初始化与析构顺序，不直接耦合 N-API 绑定层。
 */
class Application
{
  public:
    /** 获取全局唯一 Application 实例（懒加载） */
    static Application *instance();

    /** 销毁全局唯一 Application 实例及其持有的全部 Manager */
    static void destroy();

    Application(const Application &) = delete;
    Application &operator=(const Application &) = delete;

    /** 接收已启动的主循环并按依赖顺序初始化所有 Manager（幂等） */
    void onInit(std::unique_ptr<SystemManager> system);

    /** 系统管理器（主线程跨线程调度与巡检定时器） */
    SystemManager *systemManager();

    /** 全局事件管理器（解耦连接层、加速通道与任务层） */
    EventManager *eventManager();

    /** 任务管理器（主线程事件队列、同步等待栈与事件派发） */
    TaskManager *taskManager();

    /** 连接管理器（WebSocket 控制面与共享内存加速通道） */
    ConnectManager *connectManager();

    /** 宿主管理器（只读查询本地文件锁宿主表中的在线宿主列表） */
    HostManager *hostManager();

  private:
    Application();
    ~Application();

    static Application *s_instance;

    /** 按声明的逆序释放，连接退出后再销毁任务、事件和系统服务。 */
    std::unique_ptr<SystemManager> m_systemManager;
    std::unique_ptr<EventManager> m_eventManager;
    std::unique_ptr<TaskManager> m_taskManager;
    std::unique_ptr<ConnectManager> m_connectManager;
    std::unique_ptr<HostManager> m_hostManager;
    bool m_initialized = false;
};

#endif
