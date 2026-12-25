#ifndef RAPIDLINK_CLIENT_CONNECTION_BINDING_H
#define RAPIDLINK_CLIENT_CONNECTION_BINDING_H

#include <node_api.h>

#include <cstdint>
#include <deque>
#include <set>
#include <unordered_map>

#include "connect-manager/host-connect-service.h"

class EventManager;
class TaskManager;

/** N-API 连接接口绑定（导出 connection 命名空间并托管 JS 回调生命周期） */
class ConnectionBinding
{
public:
	ConnectionBinding();
	~ConnectionBinding();

	ConnectionBinding(const ConnectionBinding &) = delete;
	ConnectionBinding &operator=(const ConnectionBinding &) = delete;

	/** 绑定到指定 TaskManager / EventManager 并注册回调（支持 destroy 后重新 init） */
	void attach(TaskManager *taskManager, EventManager *eventManager);

	/** 解除 TaskManager 绑定并释放已持有的 JS 回调引用 */
	void detach();

	/** 在当前 napi_env 的 exports 上导出 connection 命名空间 */
	void define(napi_env env, napi_value exports);

	/** 释放全部持有的 JS 函数引用与 napi_async_context */
	void dispose();

private:
	/** 单个持久化 JS 函数引用包装（析构自动释放 napi_ref） */
	struct CallbackRef
	{
		CallbackRef() = default;
		~CallbackRef() { this->reset(); }
		CallbackRef(const CallbackRef &) = delete;
		CallbackRef &operator=(const CallbackRef &) = delete;

		void set(napi_env env, napi_value callback);
		void reset();

		napi_env env = nullptr;
		napi_ref ref = nullptr;
	};

	/** 单个客户端连接绑定的 JS 回调集合 */
	struct HostListeners
	{
		CallbackRef message;
		CallbackRef close;
	};

	/** N-API 导出函数入口 */
	static napi_value jsInit(napi_env env, napi_callback_info info);
	static napi_value jsDestroy(napi_env env, napi_callback_info info);
	static napi_value jsBindChannel(napi_env env, napi_callback_info info);
	static napi_value jsCloseChannel(napi_env env, napi_callback_info info);
	static napi_value jsSendMsg(napi_env env, napi_callback_info info);
	static napi_value jsSendSync(napi_env env, napi_callback_info info);
	static napi_value jsSendSyncInto(napi_env env, napi_callback_info info);
	static napi_value jsRegisterSyncBuffers(napi_env env, napi_callback_info info);
	static napi_value jsSendSyncFast(napi_env env, napi_callback_info info);
	static napi_value jsTakeSyncOverflow(napi_env env, napi_callback_info info);
	static napi_value jsOnClose(napi_env env, napi_callback_info info);
	static napi_value jsOnMsg(napi_env env, napi_callback_info info);
	static napi_value jsOnFastChannelState(napi_env env, napi_callback_info info);
	static napi_value jsRunHostAppsString(napi_env env, napi_callback_info info);

	/** 待异步派发给 JS 的绑定结果（避免在 HostConnectionService::poll 栈内重入 JS） */
	struct ReadyBind
	{
		uintptr_t token = 0U;
		uint32_t clientId = 0U;
		bool hasApp = false;
		HostAppInfo app;
	};

	/** 待异步派发给 JS 的加速通道状态变化 */
	struct ReadyFastChannelState
	{
		uint32_t clientId = 0U;
		bool active = false;
	};

	/** TaskManager / EventManager 回调入口 */
	static void onHostBindEvent(void *userData, uintptr_t token, uint32_t clientId, const HostAppInfo *app);
	static void onBindDispatch(void *userData);
	static void onFastChannelStateEvent(void *userData, uint32_t clientId, bool active);
	static void onFastChannelStateDispatch(void *userData);
	static void onHostCloseEvent(void *userData, uint32_t clientId);
	static void onHostMessageEvent(void *userData, uint32_t clientId, const uint8_t *data, uint32_t len);

	/** 查询当前任务层是否处于同步等待栈中 */
	bool isWaitingSync() const;

	/** 注册单连接消息或断线回调 */
	napi_value registerHostCallback(napi_env env, napi_callback_info info, bool isMessage);

	/** 创建并跟踪一次性绑定回调引用 */
	napi_ref trackBindCallback(napi_env env, napi_value callback);

	/** 释放已预注册的同步收发缓冲区持久化引用与指针缓存 */
	void clearSyncBuffers();

	napi_env m_env = nullptr;
	napi_async_context m_asyncContext = nullptr;
	TaskManager *m_taskManager = nullptr;
	EventManager *m_eventManager = nullptr;
	int m_bindListenerId = -1;
	int m_fastChannelStateListenerId = -1;
	CallbackRef m_fastChannelStateCallback;
	std::unordered_map<uint32_t, HostListeners> m_hostListeners;
	std::set<napi_ref> m_pendingBindCallbacks;
	std::deque<ReadyBind> m_readyBinds;
	std::deque<ReadyFastChannelState> m_readyFastChannelStates;
	/** sendSyncInto/sendSyncFast 回复超过目标缓冲容量时暂存的完整回复帧，由 takeSyncOverflow 立即取走 */
	std::vector<uint8_t> m_syncOverflow;
	/** 预注册的复用同步收发缓冲区（持久化 napi_ref + 缓存裸指针，消除逐次 TypedArray 查表开销） */
	napi_ref m_syncReqRef = nullptr;
	napi_ref m_syncReplyRef = nullptr;
	const uint8_t *m_syncReqData = nullptr;
	uint32_t m_syncReqCap = 0U;
	uint8_t *m_syncReplyData = nullptr;
	uint32_t m_syncReplyCap = 0U;
};

/** 初始化底层 Application 并在 exports 上注册 connection 命名空间 */
void registerConnectionApi(napi_env env, napi_value exports);

#endif
