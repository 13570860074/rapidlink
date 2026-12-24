#ifndef FTHREAD_DISPATCH_SERVICE_H
#define FTHREAD_DISPATCH_SERVICE_H

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include "runtime-sdk.h"
#include "thread-dispatch/thread-dispatch.h"

namespace runtime
{

/** 主线程派发配置（实例级，彻底无全局静态状态） */
struct FThreadDispatchConfig
{
	runtime_dispatch_mode_t mode = RUNTIME_DISPATCH_PLATFORM;
	runtime_wakeup_callback_t onWakeup = NULL;
	void *wakeupUserData = NULL;
};

/** Runtime 统一的主线程任务投递服务 */
class FThreadDispatchService
{
public:
	typedef void (*FCallback)(void *userData);

	explicit FThreadDispatchService(const FThreadDispatchConfig &config = FThreadDispatchConfig());
	~FThreadDispatchService();

	/** 检查当前构建平台是否支持指定派发模式 */
	static bool isModeSupported(runtime_dispatch_mode_t mode);

	/** 线程安全地请求退出当前活跃的 OWNED 主循环（可跨线程、可与 runtime_destroy 并发调用） */
	static void requestGlobalStop();

	/** 在初始化主线程启动派发服务 */
	void onInit();

	/** 在初始化主线程停止派发服务 */
	void stop();

	/** 当前派发模式 */
	runtime_dispatch_mode_t mode() const;

	/** 当前调用线程是否为初始化主线程 */
	bool isOwnerThread() const;

	/** 投递主线程任务 */
	bool post(std::function<void()> task);
	bool post(FCallback callback, void *userData);

	/** 【EXTERNAL 模式】在主线程非阻塞排空一次任务队列（返回是否消费了任务） */
	bool poll();

	/** 【OWNED 模式】主循环进入/退出重入保护、排空与纯阻塞等待 */
	bool beginRun();
	void endRun();
	bool waitForWakeup();
	bool process();

private:
	FThreadDispatchConfig m_config;
	std::atomic_bool m_accepting;
	std::atomic_bool m_runningLoop;
	std::thread::id m_ownerThread;
	std::unique_ptr<FThreadDispatch> m_dispatch;

	std::mutex m_tasksMutex;
	std::vector<std::function<void()>> m_tasks;
};
} // namespace runtime


#endif
