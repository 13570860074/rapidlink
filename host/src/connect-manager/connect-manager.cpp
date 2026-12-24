#include "connect-manager.h"

namespace runtime
{

FConnectManager::FConnectManager()
	: m_hostConnectService(NULL)
{
}

FConnectManager::~FConnectManager()
{
	if (this->m_hostConnectService != NULL)
	{
		delete this->m_hostConnectService;
		this->m_hostConnectService = NULL;
	}
}

void FConnectManager::onInit()
{
	this->m_hostConnectService = new FHostConnectService();
	this->m_hostConnectService->onInit();
}

FHostConnectService *FConnectManager::hostConnectService()
{
	return this->m_hostConnectService;
}

bool FConnectManager::sendBinaryMsgToScript(unsigned int client, const uint8_t *data, uint32_t len)
{
	if (this->m_hostConnectService != NULL)
	{
		return this->m_hostConnectService->sendBinaryMsg(client, data, len);
	}
	return false;
}

bool FConnectManager::sendBinaryPartsToScript(unsigned int client, const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen)
{
	if (this->m_hostConnectService != NULL)
	{
		return this->m_hostConnectService->sendBinaryParts(client, head, headLen, body, bodyLen);
	}
	return false;
}
} // namespace runtime
