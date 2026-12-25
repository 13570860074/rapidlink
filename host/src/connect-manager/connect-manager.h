#ifndef FCONNECTMANAGER_H
#define FCONNECTMANAGER_H

#include "host-connect/host-connect-service.h"
#include <cstdint>

namespace runtime
{

/** 网络连接管理器 */
class FConnectManager
{
public:
	FConnectManager();
	~FConnectManager();

	FConnectManager(const FConnectManager &) = delete;
	FConnectManager &operator=(const FConnectManager &) = delete;

	/** 初始化网络服务 */
	void onInit();

	/** 宿主连接服务 */
	FHostConnectService *hostConnectService();

	/** 发送消息到脚本 */
	bool sendBinaryMsgToScript(unsigned int client, const uint8_t *data, uint32_t len);

	/** 两段式散聚发送消息到脚本（包头 + 负载直写共享内存） */
	bool sendBinaryPartsToScript(unsigned int client, const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen);

private:
	FHostConnectService *m_hostConnectService;
};
} // namespace runtime

#endif
