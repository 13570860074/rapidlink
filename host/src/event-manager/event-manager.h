#ifndef FEVENT_MANAGER_H
#define FEVENT_MANAGER_H

#include "FEvent.h"

namespace runtime
{

    /**
     * Host 内部全局事件类型（对标 client 侧 EventManager::EEventType）：
     * 解耦连接传输层（connect-manager）与宿主发现、任务调度及其他 HTTP 业务服务。
     */
    enum EEventType
    {
        /** WebSocket / HTTP 同端口监听绑定就绪（参数: int boundPort） */
        kConnect_Listening = 0,
        /** 连接层收到同端口 HTTP 请求并交由业务模块路由处理（参数: const FHttpRequest *req, FHttpResponse *resp） */
        kConnect_HttpMsg,
        /** 客户端完成握手上线，同步协商后的信封协议版本（参数: uint32_t clientId, uint32_t envelopeVersion） */
        kConnect_Open,
        /** 已完成握手的客户端连接关闭（参数: uint32_t clientId） */
        kConnect_Close,
        /** 收到客户端完整二进制信封帧（参数: uint32_t clientId, const uint8_t *data, uint32_t len） */
        kConnect_RecvMsg,
    };

    /** Host 全局内部事件总线（基于 FEvent） */
    class FEventManager : public FEvent
    {
    public:
        FEventManager();
        ~FEventManager() override;

        FEventManager(const FEventManager &) = delete;
        FEventManager &operator=(const FEventManager &) = delete;

        void onInit();
    };

} // namespace runtime

#endif
