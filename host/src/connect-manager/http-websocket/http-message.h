#ifndef FHTTP_MESSAGE_H
#define FHTTP_MESSAGE_H

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace rapidlink
{

    /** HTTP 请求快照，供轮询服务和上层路由读取，无需持有底层连接。 */
    struct FHttpRequest
    {
        /** 接收请求的宿主监听端口。 */
        uint32_t port = 0U;
        /** HTTP 请求方法。 */
        std::string method;
        /** 原始请求 URI，保留查询参数。 */
        std::string uri;
        /** Origin 请求头，未提供时为空。 */
        std::string origin;
        /** Content-Type 请求头，未提供时为空。 */
        std::string contentType;
        /** 底层解析出的全部请求头，包含上面单独提取的字段。 */
        std::vector<std::pair<std::string, std::string>> headers;
        /** 原始请求体，读取二进制信封时以 size() 为准，内容可包含空字节。 */
        std::string body;
    };

    /** HTTP 响应报文，未匹配路由时默认返回 404。 */
    struct FHttpResponse
    {
        /** 路由处理方填充响应后置为 true，供上层判断请求是否已处理。 */
        bool handled = false;
        /** 写入 HTTP 响应的状态码。 */
        uint16_t statusCode = 404U;
        /** 供上层读取的状态说明，WebSocket++ 根据状态码生成响应状态行。 */
        std::string statusText = "Not Found";
        /** 响应体的媒体类型，204 响应会跳过此字段。 */
        std::string contentType = "text/plain; charset=utf-8";
        /** 额外的响应头，例如轮询服务设置的跨域响应头。 */
        std::vector<std::pair<std::string, std::string>> headers;
        /** 文本或二进制响应体，204 响应始终发送空正文。 */
        std::string body = "Not Found";

        /** 按名称区分大小写查找，覆盖首个同名响应头，未找到时追加。 */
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

} // namespace rapidlink

#endif
