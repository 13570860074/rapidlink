#include "connect-manager.h"
#ifdef __EMSCRIPTEN__
#include "host-connect/wasm-host-connect-service.h"
#else
#include "host-connect/native-host-connect-service.h"
#endif

namespace runtime
{

FConnectManager::FConnectManager()
	: m_hostConnectService(NULL)
{
}

FConnectManager::~FConnectManager()
{
	delete this->m_hostConnectService;
	this->m_hostConnectService = NULL;
}

void FConnectManager::onInit()
{
#ifdef __EMSCRIPTEN__
	this->m_hostConnectService = new FWasmHostConnectService();
#else
	this->m_hostConnectService = new FNativeHostConnectService();
#endif
	this->m_hostConnectService->onInit();
}

FHostConnectService *FConnectManager::hostConnectService()
{
	return this->m_hostConnectService;
}

bool FConnectManager::sendBinaryMsgToScript(unsigned int client, const uint8_t *data, uint32_t len)
{
	return this->m_hostConnectService->sendBinaryMsg(client, data, len);
}

bool FConnectManager::sendBinaryPartsToScript(unsigned int client, const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen)
{
	return this->m_hostConnectService->sendBinaryParts(client, head, headLen, body, bodyLen);
}
} // namespace runtime
