#ifndef FHTTP_MESSAGE_H
#define FHTTP_MESSAGE_H

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace runtime
{

/**
 * 纯传输层 HTTP 请求报文：
 * 连接层仅负责解析协议头与字节流载荷，不包含任何业务路由或跨域策略。
 * body 使用二进制安全的 std::string（按 data + size 存储，兼容 UTF-8 文本与任意二进制数据）。
 */
struct FHttpRequest
{
    uint32_t port = 0U;
    std::string method;
    std::string uri;
    std::string origin;
    std::string contentType;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
};

/**
 * 纯传输层 HTTP 响应报文：
 * 由上层事件监听方匹配路由后填充状态码、响应头与响应体，并将 handled 置为 true。
 */
struct FHttpResponse
{
    bool handled = false;
    uint16_t statusCode = 404U;
    std::string statusText = "Not Found";
    std::string contentType = "text/plain; charset=utf-8";
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body = "Not Found";

    void setHeader(const std::string &key, const std::string &value)
    {
        for (size_t i = 0U; i < this->headers.size(); ++i)
        {
            if (this->headers[i].first == key)
            {
                this->headers[i].second = value;
                return;
            }
        }
        this->headers.push_back(std::make_pair(key, value));
    }
};

} // namespace runtime

#endif
