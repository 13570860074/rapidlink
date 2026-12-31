#ifndef FCONNECTMANAGER_H
#define FCONNECTMANAGER_H

#include "host-connect/host-connect-service.h"
#include <cstdint>
#include <memory>

namespace rapidlink
{

    /**
     * 宿主端连接管理器，向上层提供统一的客户端通信接口。
     * onInit() 按编译目标选择 Native 或 WASM 连接服务，后续操作由该服务执行。
     */
    class FConnectManager
    {
      public:
        /** 构造时尚未创建连接服务，使用前需先调用 onInit()。 */
        FConnectManager();
        /** 释放当前平台的连接服务及其持有的连接资源。 */
        ~FConnectManager();

        FConnectManager(const FConnectManager &) = delete;
        FConnectManager &operator=(const FConnectManager &) = delete;

        /** 创建并初始化当前平台的连接服务。 */
        void onInit();

        /** 返回宿主端口。Native 未监听时返回 0，WASM 返回虚拟端口。 */
        int port() const { return m_service->port(); }
        /** 轮询共享内存通道，WASM 同时检查客户端槽位变化。返回 true 表示本轮有活动。 */
        bool poll() { return m_service->poll(); }
        /** 主动断开已完成握手的客户端，ID 无效或客户端未登记时返回 false。 */
        bool disconnectClient(uint32_t clientId) { return m_service->disconnectClient(clientId); }

        /** 主线程主动轮询同步回复时，暂停 Native 共享内存通道的请求唤醒通知。 */
        void beginSyncWait() { m_service->beginSyncWait(); }
        /** 同步栈内临时挂载/撤销休眠唤醒。挂载后若有可读请求，须跳过休眠。 */
        bool setSyncSleeping(bool sleeping) { return m_service->setSyncSleeping(sleeping); }
        /** 退出最外层同步等待时恢复正常派发。 */
        void endSyncWait() { m_service->endSyncWait(); }
        /** WASM 等待共享内存状态变化，返回 true 时继续轮询。Native 由任务层负责等待。 */
        bool waitForRequest() { return m_service->waitForRequest(); }
        /** 查询当前运行环境是否支持同步等待回复。 */
        bool supportsSyncWait() const { return m_service->supportsSyncWait(); }

        /**
         * 按协商的信封版本为 Native 客户端创建或复用共享内存通道。
         * 成功时通过 name 返回映射名称，新通道需另行调用 activateFastChannel() 启用。
         */
        bool createFastChannel(uint32_t clientId, uint32_t version, std::string &name)
        {
            return m_service->createFastChannel(clientId, version, name);
        }
        /** 启用已准备好的通道，允许宿主通过共享内存向该客户端发送消息。 */
        bool isFastChannel(uint32_t id) { return m_service->isFastChannel(id); }
        bool activateFastChannel(uint32_t clientId) { return m_service->activateFastChannel(clientId); }
        /** 关闭指定客户端的共享内存通道，释放对应的传输资源。 */
        void closeFastChannel(uint32_t clientId) { m_service->closeFastChannel(clientId); }

        /**
         * 将信封头和可选负载作为一条消息发送，bodyLen 为 0 时 body 可为空。
         * Native 优先使用共享内存，仅在通道未启用时转交 HTTP 或 WebSocket 发送。
         */
        bool sendBinaryParts(uint32_t clientId, const uint8_t *head, uint32_t headLen, const uint8_t *body,
                             uint32_t bodyLen);

      private:
        /** 管理器独占的平台连接服务，负责握手、会话管理和消息收发。 */
        std::unique_ptr<FHostConnectionService> m_service;
    };
} // namespace rapidlink

#endif
