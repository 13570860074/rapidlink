#include "websocket-client.h"

#include <utility>

WebSocketClient::WebSocketClient(WebSocketClientEventSink sink)
{
	this->m_sink = std::move(sink);
	this->m_open = false;
	this->m_endpoint.clear_access_channels(websocketpp::log::alevel::all);
	this->m_endpoint.set_error_channels(websocketpp::log::elevel::none);
	this->m_endpoint.init_asio();
}

WebSocketClient::~WebSocketClient()
{
	this->close();
	if (this->m_thread.joinable() && this->m_thread.get_id() != std::this_thread::get_id())
	{
		this->m_thread.join();
	}
}

bool WebSocketClient::start(const std::string &url)
{
	if (this->m_thread.joinable() || url.empty())
	{
		return false;
	}
	try
	{
		this->m_stopRequested.store(false);
		this->m_thread = std::thread(&WebSocketClient::run, this, url);
		return true;
	}
	catch (...)
	{
		return false;
	}
}

/** 连接和 socket 回调只运行在工作线程，禁止在此处直接调用 JS。 */
void WebSocketClient::run(const std::string &url)
{
	websocketpp::lib::error_code ec;
	auto connection = this->m_endpoint.get_connection(url, ec);
	if (ec)
	{
		this->notifyError(ec.message());
		this->notify(WebSocketClientEventType::Close);
		return;
	}
	connection->set_open_handler([this](websocketpp::connection_hdl handle) { this->onOpen(handle); });
	connection->set_close_handler([this](websocketpp::connection_hdl) { this->onClose(); });
	connection->set_fail_handler([this](websocketpp::connection_hdl) { this->onFail(); });
	connection->set_message_handler([this](websocketpp::connection_hdl, WebSocketMessage message) {
		this->onMessage(message);
	});
	{
		std::lock_guard<std::mutex> lock(this->m_handleMutex);
		if (this->m_stopRequested.load())
		{
			return;
		}
	}
	this->m_endpoint.connect(connection);
	this->m_endpoint.run();
	this->m_open.store(false);
}

bool WebSocketClient::sendBinaryMsg(const uint8_t *data, uint32_t len)
{
	std::lock_guard<std::mutex> lock(this->m_handleMutex);
	if (!this->m_open.load() || data == nullptr || len == 0U)
	{
		return false;
	}
	try
	{
		this->m_endpoint.send(this->m_handle, data, len, websocketpp::frame::opcode::BINARY);
		return true;
	}
	catch (...)
	{
		return false;
	}
}

void WebSocketClient::close()
{
	this->m_stopRequested.store(true);
	std::lock_guard<std::mutex> lock(this->m_handleMutex);
	try
	{
		if (this->m_open.load())
		{
			websocketpp::lib::error_code ec;
			this->m_endpoint.close(this->m_handle, websocketpp::close::status::normal, "", ec);
		}
		this->m_endpoint.stop();
	}
	catch (...)
	{
	}
	this->m_open.store(false);
}

void WebSocketClient::onOpen(websocketpp::connection_hdl handle)
{
	{
		std::lock_guard<std::mutex> lock(this->m_handleMutex);
		this->m_handle = handle;
		this->m_open.store(true);
	}
	this->notify(WebSocketClientEventType::Open);
}

void WebSocketClient::onClose()
{
	{
		std::lock_guard<std::mutex> lock(this->m_handleMutex);
		this->m_open.store(false);
	}
	this->notify(WebSocketClientEventType::Close);
}

void WebSocketClient::onFail()
{
	{
		std::lock_guard<std::mutex> lock(this->m_handleMutex);
		this->m_open.store(false);
	}
	this->notifyError("WebSocket connection failed");
	this->notify(WebSocketClientEventType::Close);
}

void WebSocketClient::onMessage(WebSocketMessage message)
{
	if (message->get_opcode() != websocketpp::frame::opcode::value::BINARY)
	{
		return;
	}
	const std::string &payload = message->get_payload();
	this->notifyMessage(reinterpret_cast<const uint8_t *>(payload.data()), static_cast<uint32_t>(payload.size()));
}

void WebSocketClient::notify(WebSocketClientEventType type)
{
	this->m_sink(WebSocketClientEvent{type, {}, {}});
}

void WebSocketClient::notifyError(const std::string &error)
{
	this->m_sink(WebSocketClientEvent{WebSocketClientEventType::Error, {}, error});
}

void WebSocketClient::notifyMessage(const uint8_t *data, uint32_t len)
{
	if (data == nullptr || len == 0U)
	{
		return;
	}
	WebSocketClientEvent event{WebSocketClientEventType::Message, {}, {}};
	event.data.assign(data, data + len);
	this->m_sink(std::move(event));
}
