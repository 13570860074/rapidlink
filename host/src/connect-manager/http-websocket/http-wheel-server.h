#ifndef FHTTPWHEELSERVER_H
#define FHTTPWHEELSERVER_H

#include "http-message.h"
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace rapidlink
{

    /**
     * 浏览器执行同步 XHR 时无法处理 WebSocket 回调，改由 HTTP 长轮询收发信封。
     * 每个 clientId 独立维护等待项、下行队列和挂起的 HTTP 响应。
     * 三者均为空时，后续下行帧恢复经 WebSocket 发送。
     * 底层连接和续期定时器由 FWebSocketServer 管理。
     */
    class FHttpWheelServer
    {
    public:
        /** 逐帧投递入站信封，data 仅在本次回调期间有效。 */
        using BinaryMessageHandler = std::function<void(uint32_t clientId, const uint8_t *data, uint32_t len)>;
        /** 完成本轮挂起的 HTTP 响应，在释放会话锁后调用。 */
        using DeferredReplyFn = std::function<void(uint16_t statusCode, std::string &&body)>;

        /** 同步 XHR 使用的固定路径，匹配时忽略查询参数。 */
        static const char *kWheelPath;

        /** 创建空的轮询会话表。 */
        FHttpWheelServer();
        /** 释放所有会话并通知尚未完成的轮询。 */
        ~FHttpWheelServer();

        FHttpWheelServer(const FHttpWheelServer &) = delete;
        FHttpWheelServer &operator=(const FHttpWheelServer &) = delete;

        /** 判断 URI 是否命中 HTTP 同步轮询路由。 */
        static bool isWheelRoute(const std::string &uri);

        /** 为即时和延迟响应设置相同的跨域、私有网络访问及缓存策略。 */
        static void attachCorsHeaders(const std::string &origin, FHttpResponse &resp);

        /** WebSocket 连接建立时，用同一个 clientId 登记轮询会话。 */
        void addClient(uint32_t clientId);

        /** WebSocket 断开时移除会话，以 410 结束挂起的轮询。 */
        void removeClient(uint32_t clientId);

        /** 服务端停止时清空全部会话，以 410 结束所有挂起的轮询。 */
        void clear();

        /**
         * 处理已匹配轮询路径的请求。POST 可携带一批入站信封，也可用空请求体继续轮询。
         * 返回 true 时已保存 deferFn，调用方需挂起响应并用 outClientId 和 outDeferToken 安排续期。
         * 返回 false 时 resp 已填好，可立即发送。
         */
        bool handleHttp(const FHttpRequest &req, FHttpResponse &resp, DeferredReplyFn deferFn, uint64_t &outDeferToken, uint32_t &outClientId, const BinaryMessageHandler &onRecvMsg);

        /** 仅结束令牌匹配的本轮 HTTP 请求，保留同步等待项，供浏览器继续轮询。 */
        void expireDeferred(uint32_t clientId, uint64_t deferToken);

        /**
         * 返回 true 表示轮询服务已接收该帧，有挂起的请求时立即唤醒。
         * 返回 false 时由调用方继续通过 WebSocket 发送。
         */
        bool tryEnqueueOutbound(uint32_t clientId, const uint8_t *msg, uint32_t len);

    private:
        /** 一条带 EXPECT_REPLY 的入站信封对应一个等待项，嵌套调用可同时保留多项。 */
        struct FWaitEntry
        {
            uint64_t id;
            uint64_t seq;
        };

        /** 同一 WebSocket 连接上的多轮 XHR 共享这份状态。 */
        struct FClientSession
        {
            /** 尚未收到响应或取消帧的等待项。 */
            std::vector<FWaitEntry> pendingWaits;
            /** 请求、流和事件均按原始 (id, seq) 登记。 */
            void addWait(uint64_t id, uint64_t seq);
            /** 仅整条任务取消时匹配同一 ID 的全部序号。 */
            void removeWait(uint64_t id, uint64_t seq, bool allSeq);

            /** 按发送顺序保存的完整信封，供下一次 HTTP 响应批量取走。 */
            std::vector<std::string> sendQueue;
            /** 每个客户端最多保留一个挂起的响应回调。 */
            DeferredReplyFn deferredReply;
            /** 当前挂起请求的令牌，防止旧定时器结束新一轮请求。 */
            uint64_t deferToken = 0ULL;
        };

        /** 调用方持有 m_mutex，按入队顺序拼接信封并清空队列。 */
        static std::string drainQueueLocked(std::vector<std::string> &queue);

    private:
        /** 保护会话表、会话内部状态和令牌分配，外部回调均在锁外执行。 */
        mutable std::mutex m_mutex;
        /** 所有会话共用的轮询令牌计数器，与信封 ID 独立。 */
        uint64_t m_nextDeferToken;
        /** 按 WebSocket 的 clientId 索引轮询会话。 */
        std::unordered_map<uint32_t, FClientSession> m_sessions;
    };

} // namespace rapidlink

#endif
