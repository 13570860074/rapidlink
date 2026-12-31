#ifndef RAPIDLINK_CLIENT_CONNECT_MANAGER_H
#define RAPIDLINK_CLIENT_CONNECT_MANAGER_H

#include "connect-manager/connection-types.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

class HostConnectionService;

/**
 * Native 客户端连接管理器，向应用层提供宿主绑定、消息收发和同步等待接口。
 * 宿主连接服务负责维护各个会话，并在 WebSocket 和共享内存通道之间选择发送路径。
 */
class ConnectManager
{
  public:
    /** 创建连接服务，传入应用提供的同步等待状态查询和待处理事件派发回调。 */
    explicit ConnectManager(const ConnectionDispatch &dispatch);
    /** 释放连接服务并清理尚未关闭的会话。 */
    ~ConnectManager();

    ConnectManager(const ConnectManager &) = delete;
    ConnectManager &operator=(const ConnectManager &) = delete;

    /** 启用连接事件接收，注册共享内存通道就绪及回退回调。 */
    void onInit();

    /** 停止接收新事件，清空待处理事件并关闭所有宿主会话。可重复调用。 */
    void destroy();

    /**
     * 返回本轮处理的事件数。先处理整批连接事件，再用 maxEvents 的剩余额度轮询共享内存。
     * 连接事件按批处理，因此返回值可能超过 maxEvents。
     * tryDirect 可借助 userData 直接匹配并消费同步回复，回调中不得调用 JS 或重入。
     */
    size_t poll(size_t maxEvents = 128U, DirectMessageFn tryDirect = nullptr, void *userData = nullptr);

    /** 主线程主动轮询同步回复时，暂停共享内存通道的回复唤醒通知。 */
    void beginSyncWait();

    /** 主线程退出同步等待后，安排恢复共享内存通道的回复唤醒通知。 */
    void endSyncWait();

    /** 判断主线程是否正在执行共享内存通道的消息派发循环。 */
    bool isFastChannelDispatching() const;

    /**
     * 连接本机指定端口，携带 metadata 发起握手。
     * 绑定结果通过事件返回，token 用于关联本次请求。probe 为 true 时跳过共享内存协商。
     */
    void bind(uint32_t port, uintptr_t token, bool probe, const std::vector<uint8_t> &metadata);

    /** 按客户端本地分配的会话 ID 关闭宿主连接及其共享内存通道。 */
    void close(uint32_t clientId);

    /**
     * 优先通过共享内存发送二进制消息，未建立通道或通道已关闭时使用 WebSocket。
     * 通道正在打开或本次共享内存发送失败时返回 false，避免通过 WebSocket 重发。
     */
    bool sendBinary(uint32_t clientId, const uint8_t *data, uint32_t len, const uint8_t *payload = nullptr,
                    uint32_t size = 0);

  private:
    /** 由管理器独占，所有宿主会话共用同一个连接服务实例。 */
    const std::unique_ptr<HostConnectionService> m_hostService;
};

#endif
