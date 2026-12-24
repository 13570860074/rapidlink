#include "connect-manager.h"

ConnectManager::ConnectManager()
	: FManager()
{
	this->m_hostservice.reset(new HostConnectionService());
}

ConnectManager::~ConnectManager()
{
	this->destroy();
}

/** 初始化连接服务 */
void ConnectManager::onInit()
{
	this->m_hostservice->init();
}

/** 关闭连接服务并清理会话 */
void ConnectManager::destroy()
{
	if (this->m_hostservice != nullptr)
	{
		this->m_hostservice->destroy();
	}
}

/** 轮询连接服务 */
size_t ConnectManager::poll(size_t maxEvents, HostFastChannel::DirectMessageFn tryDirect, void *userData)
{
	if (maxEvents == 0U || this->m_hostservice == nullptr)
	{
		return 0U;
	}
	return this->m_hostservice->poll(maxEvents, tryDirect, userData);
}

void ConnectManager::beginSyncWait()
{
	if (this->m_hostservice != nullptr)
	{
		this->m_hostservice->beginSyncWait();
	}
}

void ConnectManager::endSyncWait()
{
	if (this->m_hostservice != nullptr)
	{
		this->m_hostservice->endSyncWait();
	}
}

bool ConnectManager::isFastChannelDispatching() const
{
	return this->m_hostservice != nullptr && this->m_hostservice->isFastChannelDispatching();
}

/** 获取宿主连接服务 */
HostConnectionService *ConnectManager::hostConnectService()
{
	return this->m_hostservice.get();
}

/** 向宿主发送二进制消息 */
bool ConnectManager::sendBinaryMsg(uint32_t clientId, const uint8_t *data, uint32_t len)
{
	return this->m_hostservice != nullptr && this->m_hostservice->send(clientId, data, len);
}
