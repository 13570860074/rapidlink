#include "http-wheel-server.h"
#include "envelope.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <utility>

namespace rapidlink
{
    namespace
    {
        /** 同步 XHR 通过 responseText 读取响应，客户端取每个字符的低 8 位还原字节。 */
        const char *kBinaryTextMime = "text/plain; charset=x-user-defined";

        /** 去掉查询参数，避免同一路径因参数不同而匹配失败。 */
        std::string extractPath(const std::string &uri)
        {
            const size_t q = uri.find('?');
            return q == std::string::npos ? uri : uri.substr(0U, q);
        }

        /** HTTP 头名称按大小写不敏感的方式比较。 */
        bool equalsIgnoreCase(const std::string &a, const char *b)
        {
            if (b == NULL)
            {
                return false;
            }
            size_t i = 0U;
            for (; i < a.size() && b[i] != '\0'; ++i)
            {
                const unsigned char ca = static_cast<unsigned char>(a[i]);
                const unsigned char cb = static_cast<unsigned char>(b[i]);
                if (std::tolower(ca) != std::tolower(cb))
                {
                    return false;
                }
            }
            return i == a.size() && b[i] == '\0';
        }

        /** 从请求头读取关联的 WebSocket 客户端 ID，缺失或解析失败时返回 0。 */
        uint32_t parseClientIdHeader(const FHttpRequest &req)
        {
            for (size_t i = 0U; i < req.headers.size(); ++i)
            {
                if (equalsIgnoreCase(req.headers[i].first, "X-RapidLink-Client-Id"))
                {
                    const std::string &val = req.headers[i].second;
                    if (val.empty())
                    {
                        return 0U;
                    }
                    char *endPtr = NULL;
                    const unsigned long parsed = std::strtoul(val.c_str(), &endPtr, 10);
                    if (endPtr == val.c_str() || *endPtr != '\0' || parsed == 0UL || parsed > 0xFFFFFFFFUL)
                    {
                        return 0U;
                    }
                    return static_cast<uint32_t>(parsed);
                }
            }
            return 0U;
        }

        /** 判断客户端是否要求清除当前连接上的轮询等待项。 */
        bool hasWheelResetHeader(const FHttpRequest &req)
        {
            for (size_t i = 0U; i < req.headers.size(); ++i)
            {
                if (equalsIgnoreCase(req.headers[i].first, "X-RapidLink-Wheel-Reset"))
                {
                    return req.headers[i].second == "1";
                }
            }
            return false;
        }

        /** 单帧视图，data 借用请求体的存储，其他字段保留登记和取消等待项所需的信息。 */
        struct FInboundSlice
        {
            const uint8_t *data = NULL;
            uint32_t len = 0U;
            uint16_t type = 0U;
            uint16_t ctrl = 0U;
            uint64_t id = 0ULL;
            uint64_t seq = 0ULL;
        };

        /**
         * 按信封头声明的长度拆分整批数据，空请求体表示本轮没有入站帧。
         * 任一帧解析失败时，调用方应丢弃整批结果，避免部分投递。
         */
        bool splitEnvelopeBatch(const std::string &body, std::vector<FInboundSlice> &outFrames)
        {
            outFrames.clear();
            if (body.empty())
            {
                return true;
            }
            const uint8_t *raw = reinterpret_cast<const uint8_t *>(body.data());
            const size_t total = body.size();
            size_t offset = 0U;
            while (offset < total)
            {
                const size_t remain = total - offset;
                if (remain < envelope_header_size(0U))
                {
                    return false;
                }
                const uint32_t version = envelope_payload_version(raw + offset, static_cast<uint32_t>(remain));
                const uint32_t headerSize = envelope_header_size(version);
                if (headerSize == 0U || remain < headerSize)
                {
                    return false;
                }
                const uint32_t payloadLen = envelope_payload_len(raw + offset, static_cast<uint32_t>(remain));
                const size_t frameLen = static_cast<size_t>(headerSize) + static_cast<size_t>(payloadLen);
                if (frameLen > remain || frameLen > 0xFFFFFFFFU)
                {
                    return false;
                }

                envelope_t decoded = {};
                if (envelope_decode(raw + offset, static_cast<uint32_t>(frameLen), &decoded) != ENVELOPE_TRUE)
                {
                    return false;
                }

                FInboundSlice slice;
                slice.data = raw + offset;
                slice.len = static_cast<uint32_t>(frameLen);
                slice.type = decoded.type;
                slice.ctrl = decoded.ctrl;
                slice.id = decoded.id;
                slice.seq = decoded.seq;
                outFrames.push_back(slice);
                offset += frameLen;
            }
            return true;
        }
    } // namespace

    const char *FHttpWheelServer::kWheelPath = "/.rapidlink/v1/wheel";

    FHttpWheelServer::FHttpWheelServer()
        : m_nextDeferToken(0ULL)
    {
    }

    FHttpWheelServer::~FHttpWheelServer()
    {
        this->clear();
    }

    bool FHttpWheelServer::isWheelRoute(const std::string &uri)
    {
        return extractPath(uri) == kWheelPath;
    }

    void FHttpWheelServer::attachCorsHeaders(const std::string &origin, FHttpResponse &resp)
    {
        resp.setHeader("Access-Control-Allow-Origin", origin.empty() ? "*" : origin);
        resp.setHeader("Access-Control-Allow-Methods", "POST, OPTIONS");
        resp.setHeader("Access-Control-Allow-Headers", "Content-Type, X-RapidLink-Client-Id, X-RapidLink-Wheel-Reset");
        resp.setHeader("Access-Control-Allow-Private-Network", "true");
        resp.setHeader("Access-Control-Max-Age", "86400");
        resp.setHeader("Vary", "Origin");
        resp.setHeader("Cache-Control", "no-store");
    }

    void FHttpWheelServer::addClient(uint32_t clientId)
    {
        if (clientId == 0U)
        {
            return;
        }
        std::lock_guard<std::mutex> lock(this->m_mutex);
        this->m_sessions[clientId];
    }

    void FHttpWheelServer::removeClient(uint32_t clientId)
    {
        DeferredReplyFn pendingReply;
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            auto it = this->m_sessions.find(clientId);
            if (it == this->m_sessions.end())
            {
                return;
            }
            pendingReply = std::move(it->second.deferredReply);
            this->m_sessions.erase(it);
        }
        if (pendingReply)
        {
            pendingReply(410U, std::string());
        }
    }

    void FHttpWheelServer::clear()
    {
        std::vector<DeferredReplyFn> pendingReplies;
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            for (auto it = this->m_sessions.begin(); it != this->m_sessions.end(); ++it)
            {
                if (it->second.deferredReply)
                {
                    pendingReplies.push_back(std::move(it->second.deferredReply));
                }
            }
            this->m_sessions.clear();
        }
        for (size_t i = 0U; i < pendingReplies.size(); ++i)
        {
            pendingReplies[i](410U, std::string());
        }
    }

    /** 在会话锁内按顺序合并下行帧，每帧保留原包头，客户端可独立拆分。 */
    std::string FHttpWheelServer::drainQueueLocked(std::vector<std::string> &queue)
    {
        if (queue.empty())
        {
            return std::string();
        }
        size_t totalBytes = 0U;
        for (size_t i = 0U; i < queue.size(); ++i)
        {
            totalBytes += queue[i].size();
        }
        std::string merged;
        merged.reserve(totalBytes);
        for (size_t i = 0U; i < queue.size(); ++i)
        {
            merged.append(queue[i]);
        }
        queue.clear();
        return merged;
    }

    /** 同一连接上的嵌套同步请求可以同时等待，按消息 ID 和帧序号去重。 */
    void FHttpWheelServer::FClientSession::addWait(uint64_t id, uint64_t seq)
    {
        pendingWaits.emplace(id, seq);
    }

    /** 用有序索引直接定位单帧或整个 ID 的范围，避免持锁逐帧扫描所有等待项。 */
    void FHttpWheelServer::FClientSession::removeWait(uint64_t id, uint64_t seq, bool allSeq)
    {
        if (allSeq)
        {
            pendingWaits.erase(pendingWaits.lower_bound({id, 0ULL}), pendingWaits.upper_bound({id, UINT64_MAX}));
        }
        else
        {
            pendingWaits.erase({id, seq});
        }
    }

    /** 将同步 HTTP 请求关联到已有 WebSocket 会话，处理上行批次和下行长轮询。 */
    bool FHttpWheelServer::handleHttp(
        const FHttpRequest &req,
        FHttpResponse &resp,
        DeferredReplyFn deferFn,
        uint64_t &outDeferToken,
        uint32_t &outClientId,
        const BinaryMessageHandler &onRecvMsg)
    {
        outDeferToken = 0ULL;
        outClientId = 0U;
        resp.handled = true;
        attachCorsHeaders(req.origin, resp);

        if (req.method == "OPTIONS")
        {
            resp.statusCode = 204U;
            resp.statusText = "No Content";
            resp.contentType.clear();
            resp.body.clear();
            return false;
        }

        if (req.method != "POST")
        {
            resp.statusCode = 405U;
            resp.statusText = "Method Not Allowed";
            resp.body = "Method Not Allowed";
            return false;
        }

        const uint32_t clientId = parseClientIdHeader(req);
        if (clientId == 0U)
        {
            resp.statusCode = 400U;
            resp.statusText = "Bad Request";
            resp.body = "Missing or invalid X-RapidLink-Client-Id";
            return false;
        }

        std::vector<FInboundSlice> inboundFrames;
        if (!splitEnvelopeBatch(req.body, inboundFrames))
        {
            resp.statusCode = 400U;
            resp.statusText = "Bad Request";
            resp.body = "Malformed envelope batch";
            return false;
        }

        /** 先登记等待项，确保上层在接收回调中立即回复时，回包也会进入轮询队列。 */
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            auto it = this->m_sessions.find(clientId);
            if (it == this->m_sessions.end())
            {
                resp.statusCode = 410U;
                resp.statusText = "Gone";
                resp.body = "Client disconnected";
                return false;
            }

            FClientSession &session = it->second;
            for (size_t i = 0U; i < inboundFrames.size(); ++i)
            {
                const FInboundSlice &frame = inboundFrames[i];
                if ((frame.ctrl & ENVELOPE_CTRL_EXPECT_REPLY) != 0U &&
                    frame.id != 0ULL &&
                    (frame.type == ENVELOPE_MESSAGE_REQUEST ||
                     frame.type == ENVELOPE_MESSAGE_STREAM ||
                     frame.type == ENVELOPE_MESSAGE_EVENT))
                {
                    session.addWait(frame.id, frame.seq);
                }
                else if (frame.type == ENVELOPE_MESSAGE_CANCEL && frame.id != 0ULL)
                {
                    session.removeWait(frame.id, frame.seq, frame.seq == 0ULL);
                }
            }
        }

        /** 上层回调可能同步调用 tryEnqueueOutbound()，因此要在释放会话锁后逐帧投递。 */
        if (onRecvMsg)
        {
            for (size_t i = 0U; i < inboundFrames.size(); ++i)
            {
                onRecvMsg(clientId, inboundFrames[i].data, inboundFrames[i].len);
            }
        }

        /** 回调期间连接可能已断开，也可能已有回包，重新查找会话后再决定是否挂起。 */
        static const std::string moreUploadUri = std::string(kWheelPath) + "?more=1";
        const bool resetWheel = hasWheelResetHeader(req);
        DeferredReplyFn replacedReply;
        bool deferred = false;
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            auto it = this->m_sessions.find(clientId);
            if (it == this->m_sessions.end())
            {
                resp.statusCode = 410U;
                resp.statusText = "Gone";
                resp.body = "Client disconnected";
                return false;
            }

            FClientSession &session = it->second;
            if (resetWheel)
            {
                /** 重置时保留已入队的帧，让本次请求取走剩余数据。 */
                session.pendingWaits.clear();
                replacedReply = std::move(session.deferredReply);
            }
            else if (req.uri == moreUploadUri)
            {
                /** 反调回复可能在后续批次中。立即确认上传，所有下行帧保留到最后一批再取。 */
                resp.statusCode = 204U;
                resp.statusText = "No Content";
                resp.contentType.clear();
                resp.body.clear();
                return false;
            }
            if (!session.sendQueue.empty() || session.pendingWaits.empty() || !deferFn)
            {
                resp.statusCode = 200U;
                resp.statusText = "OK";
                resp.contentType = kBinaryTextMime;
                resp.body = drainQueueLocked(session.sendQueue);
                deferred = false;
            }
            else
            {
                /** 新请求接替旧请求，旧回调移到锁外用空响应结束。 */
                replacedReply = std::move(session.deferredReply);
                session.deferredReply = std::move(deferFn);
                session.deferToken = ++this->m_nextDeferToken;
                outDeferToken = session.deferToken;
                outClientId = clientId;
                deferred = true;
            }
        }

        if (replacedReply)
        {
            replacedReply(200U, std::string());
        }
        return deferred;
    }

    /** 超时只结束与令牌匹配的这一次 HTTP 挂起，业务调用可以继续等待下一轮轮询。 */
    void FHttpWheelServer::expireDeferred(uint32_t clientId, uint64_t deferToken)
    {
        if (clientId == 0U || deferToken == 0ULL)
        {
            return;
        }
        DeferredReplyFn expiredReply;
        std::string body;
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            auto it = this->m_sessions.find(clientId);
            /** 旧定时器可能在下一轮开始后才触发，只允许它结束原先挂起的请求。 */
            if (it == this->m_sessions.end() ||
                it->second.deferToken != deferToken ||
                !it->second.deferredReply)
            {
                return;
            }
            expiredReply = std::move(it->second.deferredReply);
            body = drainQueueLocked(it->second.sendQueue);
        }
        if (expiredReply)
        {
            expiredReply(200U, std::move(body));
        }
    }

    /** 判定下行帧是否应由 HTTP 接管。已有挂起请求时可直接唤醒并交付积压数据。 */
    bool FHttpWheelServer::tryEnqueueOutbound(uint32_t clientId, const uint8_t *msg, uint32_t len)
    {
        if (clientId == 0U || msg == NULL || len == 0U)
        {
            return false;
        }

        DeferredReplyFn wakeReply;
        std::string wakeBody;
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            auto it = this->m_sessions.find(clientId);
            if (it == this->m_sessions.end())
            {
                return false;
            }

            FClientSession &session = it->second;
            /** 等待结束后仍要先送完队列中的帧，避免后续 WebSocket 消息越过它们。 */
            if (session.pendingWaits.empty() && session.sendQueue.empty() && !session.deferredReply)
            {
                return false;
            }

            /** 同步 XHR 期间所有下行帧都走同一队列，包括宿主发起的嵌套调用。 */
            session.sendQueue.push_back(std::string(reinterpret_cast<const char *>(msg), static_cast<size_t>(len)));

            if (len >= envelope_header_size(0U))
            {
                const uint16_t type = envelope_payload_type(msg, len);
                const uint64_t id = envelope_payload_id(msg, len);
                const uint64_t seq = envelope_payload_seq(msg, len);

                if (id != 0ULL && (type == ENVELOPE_MESSAGE_RESPONSE || type == ENVELOPE_MESSAGE_CANCEL))
                {
                    session.removeWait(id, seq, type == ENVELOPE_MESSAGE_CANCEL && seq == 0ULL);
                }
            }

            if (session.deferredReply)
            {
                /** 在同一把锁下取走回调和数据，避免续期定时器重复完成本轮响应。 */
                wakeReply = std::move(session.deferredReply);
                wakeBody = drainQueueLocked(session.sendQueue);
            }
        }

        if (wakeReply)
        {
            wakeReply(200U, std::move(wakeBody));
        }
        return true;
    }

} // namespace rapidlink
