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

/** 主线程事件循环派发模式（内部实现用） */
enum class EDispatchMode : uint32_t
{
	/** 接入平台原生主循环自动派发（Windows HWND_MESSAGE / macOS GCD） */
	Platform = 0,
	/** 外部主循环托管：后台有任务时触发 onWakeup，由宿主主线程调用 runtime_poll() 排空 */
	External = 1
};

/** 主线程派发配置（实例级，彻底无全局静态状态） */
struct FThreadDispatchConfig
{
	EDispatchMode mode = EDispatchMode::Platform;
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
	static bool isModeSupported(EDispatchMode mode);

	/** 在初始化主线程启动派发服务 */
	void onInit();

	/** 在初始化主线程停止派发服务 */
	void stop();

	/** 当前派发模式 */
	EDispatchMode mode() const;

	/** 当前调用线程是否为初始化主线程 */
	bool isOwnerThread() const;

	/** 投递主线程任务 */
	bool post(std::function<void()> task);
	bool post(FCallback callback, void *userData);

	/** 【EXTERNAL 模式】在主线程非阻塞排空一次任务队列（返回是否消费了任务） */
	bool poll();

	/** 在主线程排空当前待处理任务队列 */
	bool process();

private:
	FThreadDispatchConfig m_config;
	std::atomic_bool m_accepting;
	std::thread::id m_ownerThread;
	std::unique_ptr<FThreadDispatch> m_dispatch;

	std::mutex m_tasksMutex;
	std::vector<std::function<void()>> m_tasks;
};
} // namespace runtime


#endif
