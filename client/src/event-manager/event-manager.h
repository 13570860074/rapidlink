#ifndef RAPIDLINK_CLIENT_EVENT_MANAGER_H
#define RAPIDLINK_CLIENT_EVENT_MANAGER_H

#include "FEvent.h"
#include "application/manager.h"

/** Native 全局事件类型（仅包含连接层向外抛出的桥接事件，对标 runtime 的 EEventType） */
enum EEventType
{
	/** Host 绑定完成或失败（参数: uintptr_t token, uint32_t clientId, const HostAppInfo *app） */
	kHostBridge_Bind = 0,
	/** Host 连接就绪，同步协商后的信封版本（参数: uint32_t clientId, uint32_t envelopeVersion） */
	kHostBridge_Open,
	/** Host 连接关闭（参数: uint32_t clientId） */
	kHostBridge_Close,
	/** 收到 Host 业务消息（参数: uint32_t clientId, const uint8_t *data, uint32_t len） */
	kHostBridge_RecvMsg,
	/** Host 共享内存加速通道状态变化（参数: uint32_t clientId, bool active） */
	kHostBridge_FastChannelState,
};

/** Native 全局事件管理器（复用 FEvent，解耦连接层与任务层） */
class EventManager : public FManager, public FEvent
{
public:
	EventManager();
	~EventManager() override;

	EventManager(const EventManager &) = delete;
	EventManager &operator=(const EventManager &) = delete;

	/** 初始化事件管理器 */
	void onInit() override;
};

#endif
