#include "connect-manager.h"
#ifdef __EMSCRIPTEN__
#include "host-connect/wasm-host-connect-service.h"
#else
#include "host-connect/native-host-connect-service.h"
#endif

namespace rapidlink
{

    FConnectManager::FConnectManager() = default;
    FConnectManager::~FConnectManager() = default;

    void FConnectManager::onInit()
    {
#ifdef __EMSCRIPTEN__
        m_service.reset(new FWasmHostConnectionService());
#else
        m_service.reset(new FNativeHostConnectionService());
#endif
        m_service->onInit();
    }

    bool FConnectManager::sendBinaryParts(uint32_t clientId, const uint8_t *head, uint32_t headLen, const uint8_t *body,
                                          uint32_t bodyLen)
    {
        return m_service->sendBinaryParts(clientId, head, headLen, body, bodyLen);
    }
} // namespace rapidlink
