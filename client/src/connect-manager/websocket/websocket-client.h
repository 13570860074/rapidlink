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

/** WebSocket 客户端配置：静默内部访问/错误日志，状态变化统一经事件槽上抛 */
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

	/** WebSocket 传输配置 */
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

/** WebSocket 连接底层事件类型 */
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

/** WebSocket 线程复制后交给上层 service 的事件载荷。 */
struct WebSocketClientEvent
{
	/** 事件类型。 */
	WebSocketClientEventType type;
	/** 消息二进制载荷。 */
	std::vector<uint8_t> data;
	/** 错误描述文本。 */
	std::string error;
};

/** WebSocket 事件回调签名。 */
using WebSocketClientEventSink = std::function<void(WebSocketClientEvent &&)>;

/**
 * 单条 WebSocket 客户端连接。
 * WebSocketClient 自己拥有工作线程；sendBinaryMsg()/close() 支持从主线程安全调用。
 * 本类不接触 N-API，所有回调载荷均在此复制后投递到事件槽。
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

	/** 启动 WebSocket 工作线程并连接指定地址。 */
	bool start(const std::string &url);

	/** 在工作线程中建立连接并运行 ASIO 事件循环。 */
	void run(const std::string &url);

	/** 线程安全地请求发送二进制消息 */
	bool sendBinaryMsg(const uint8_t *data, uint32_t len);

	/** 请求关闭连接并停止 ASIO 事件循环 */
	void close();

private:
	/** ASIO/WebSocketPP 连接建立回调入口。 */
	void onOpen(websocketpp::connection_hdl handle);
	/** ASIO/WebSocketPP 连接关闭回调入口。 */
	void onClose();
	/** ASIO/WebSocketPP 连接失败回调入口。 */
	void onFail();
	/** ASIO/WebSocketPP 消息回调入口。 */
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
	/** 请求工作线程停止。 */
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
