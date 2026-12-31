#include "connect-manager.h"
#include "host-connect/host-connect-service.h"

ConnectManager::ConnectManager(const ConnectionDispatch &dispatch)
    : m_hostService(std::make_unique<HostConnectionService>(dispatch))
{
}

ConnectManager::~ConnectManager() = default;

/** 初始化连接服务 */
void ConnectManager::onInit()
{
    this->m_hostService->init();
}

/** 关闭连接服务并清理会话 */
void ConnectManager::destroy()
{
    this->m_hostService->destroy();
}

/** 轮询连接服务 */
size_t ConnectManager::poll(size_t maxEvents, DirectMessageFn tryDirect, void *userData)
{
    return this->m_hostService->poll(maxEvents, tryDirect, userData);
}

void ConnectManager::beginSyncWait()
{
    this->m_hostService->beginSyncWait();
}

void ConnectManager::endSyncWait()
{
    this->m_hostService->endSyncWait();
}

bool ConnectManager::isFastChannelDispatching() const
{
    return this->m_hostService->isFastChannelDispatching();
}

void ConnectManager::bind(uint32_t port, uintptr_t token, bool probe, const std::vector<uint8_t> &metadata)
{
    this->m_hostService->bind(port, token, probe, metadata);
}

void ConnectManager::close(uint32_t clientId)
{
    this->m_hostService->close(clientId);
}

/** 向宿主发送二进制消息 */
bool ConnectManager::sendBinary(uint32_t clientId, const uint8_t *data, uint32_t len, const uint8_t *payload,
                                uint32_t size)
{
    return this->m_hostService->send(clientId, data, len, payload, size);
}
