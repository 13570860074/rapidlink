#ifndef RAPIDLINK_CLIENT_WEBSOCKET_CLIENT_H
#define RAPIDLINK_CLIENT_WEBSOCKET_CLIENT_H

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <websocketpp/client.hpp>
#include <websocketpp/config/asio_no_tls_client.hpp>
#include <websocketpp/logger/stub.hpp>

/** WebSocket 客户端关闭内部访问和错误日志，状态变化统一通过事件回调上报。 */
struct WebSocketClientConfig : websocketpp::config::asio_client
{
    /** 当前 WebSocket 配置类型。 */
    using type = WebSocketClientConfig;
    /** websocketpp 基础配置类型。 */
    using base = websocketpp::config::asio_client;
    /** 静默访问日志。 */
    using alog_type = websocketpp::log::stub;
    /** 静默错误日志。 */
    using elog_type = websocketpp::log::stub;

    /** WebSocket 传输配置。 */
    struct transport_config : base::transport_config
    {
        /** 当前传输配置类型。 */
        using type = WebSocketClientConfig;
        /** 静默传输访问日志。 */
        using alog_type = websocketpp::log::stub;
        /** 静默传输错误日志。 */
        using elog_type = websocketpp::log::stub;
    };

    /** 使用本配置的 ASIO 传输端点。 */
    using transport_type = websocketpp::transport::asio::endpoint<transport_config>;
};

/** WebSocketPP 客户端端点类型。 */
using WebSocketEndpoint = websocketpp::client<WebSocketClientConfig>;
/** WebSocketPP 二进制消息指针类型。 */
using WebSocketMessage = websocketpp::config::asio_client::message_type::ptr;

/** WebSocket 连接底层事件类型。 */
enum class WebSocketClientEventType
{
    /** 连接建立。 */
    Open,
    /** 连接关闭。 */
    Close,
    /** 连接失败。 */
    Error,
    /** 收到消息。 */
    Message,
};

/** 工作线程构造的事件，消息和错误文本由事件自身持有，可移交给上层队列。 */
struct WebSocketClientEvent
{
    /** 事件类型。 */
    WebSocketClientEventType type;
    /** 消息二进制载荷。 */
    std::vector<uint8_t> data;
    /** 错误描述文本。 */
    std::string error;
};

class WebSocketClient;

/** 回调期间 source 由 WebSocketClient 自身持有，接收方不得保存其引用。 */
using WebSocketClientEventSink = std::function<void(WebSocketClient &source, WebSocketClientEvent &&)>;

/**
 * Native 客户端的一条 WebSocket 连接，独占一个工作线程。
 * 主线程可调用 sendBinary() 和 close()，工作线程通过事件回调交付结果。
 * 上层负责将事件转交给 JS 线程，本类不调用 N-API。
 */
class WebSocketClient
{
  public:
    /** 创建 WebSocket 客户端并设置事件出口。 */
    explicit WebSocketClient(WebSocketClientEventSink sink);
    /** 请求关闭连接并等待工作线程退出。 */
    ~WebSocketClient();

    WebSocketClient(const WebSocketClient &) = delete;
    WebSocketClient &operator=(const WebSocketClient &) = delete;

    /** 返回 true 表示工作线程已启动，连接建立以收到 Open 事件为准。 */
    bool start(const std::string &url);

    /** 在工作线程中建立连接并运行 ASIO 事件循环。 */
    void run(const std::string &url);

    /** 线程安全地提交二进制消息，返回 true 只表示本地端点已接受发送请求。 */
    bool sendBinary(const uint8_t *data, uint32_t len);

    /** 请求关闭连接并停止 Asio 事件循环，工作线程由析构函数等待回收。 */
    void close();

  private:
    /** 保存连接句柄并更新可发送状态后，再通知上层连接已建立。 */
    void onOpen(websocketpp::connection_hdl handle);
    /** 清除可发送状态并投递 Close 事件。 */
    void onClose();
    /** 连接失败时先投递 Error，再投递 Close。 */
    void onFail();
    /** 只接收二进制帧，忽略文本帧。 */
    void onMessage(WebSocketMessage message);

    /** 构造并投递连接状态事件。 */
    void notify(WebSocketClientEventType type);
    /** 构造并投递错误事件。 */
    void notifyError(const std::string &error);
    /** 构造并投递消息事件。 */
    void notifyMessage(const uint8_t *data, uint32_t len);

    /** 上层连接事件接收槽。 */
    WebSocketClientEventSink m_sink;
    /** WebSocket 工作线程。 */
    std::thread m_thread;
    /** 记录关闭请求，供连接尚未建立的工作线程检查。 */
    std::atomic_bool m_stopRequested{false};

    /** 底层 ASIO WebSocket 客户端端点。 */
    WebSocketEndpoint m_endpoint;

    /** 保护连接句柄与连接开关状态的互斥锁。 */
    std::mutex m_handleMutex;

    /** 当前 WebSocket 连接句柄。 */
    websocketpp::connection_hdl m_handle;

    /** 连接是否处于已打开状态。 */
    std::atomic_bool m_open;
};

#endif
