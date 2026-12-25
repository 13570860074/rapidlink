#ifndef RAPIDLINK_CLIENT_CONNECT_MANAGER_H
#define RAPIDLINK_CLIENT_CONNECT_MANAGER_H

#include "application/manager.h"
#include "connect-manager/host-connect-service.h"
#include <cstddef>
#include <cstdint>
#include <memory>

/** Native 连接管理器 */
class ConnectManager : public FManager
{
public:
	ConnectManager();
	~ConnectManager();

	ConnectManager(const ConnectManager &) = delete;
	ConnectManager &operator=(const ConnectManager &) = delete;

	/** 初始化连接服务 */
	void onInit() override;

	/** 关闭连接服务并清理会话 */
	void destroy();

	/** 轮询连接服务（可选同步直通消费回调，零中间拷贝匹配同步等待） */
	size_t poll(size_t maxEvents = 128U, HostFastChannel::DirectMessageFn tryDirect = nullptr, void *userData = nullptr);

	/** 主线程进入同步等待前关闭共享内存加速通道休眠门控 */
	void beginSyncWait();

	/** 主线程退出同步等待后恢复共享内存加速通道休眠门控 */
	void endSyncWait();

	/** 判断主线程是否正处于共享内存加速通道突发派发循环中 */
	bool isFastChannelDispatching() const;

	/** 获取宿主连接服务 */
	HostConnectionService *hostConnectService();

	/** 向宿主发送二进制消息 */
	bool sendBinaryMsg(uint32_t clientId, const uint8_t *data, uint32_t len);

private:
	/** 宿主连接服务 */
	std::unique_ptr<HostConnectionService> m_hostservice;
};

#endif
