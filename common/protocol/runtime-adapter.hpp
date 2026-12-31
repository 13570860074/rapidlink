#ifndef RAPIDLINK_RUNTIME_ADAPTER_HPP
#define RAPIDLINK_RUNTIME_ADAPTER_HPP
#include "runtime-types.h"
#include <stddef.h>

namespace rapidlink
{
    /**
     * Host 与 Client 共用的非拥有连接视图，只保存本地连接 ID。
     * 销毁视图不会关闭连接。断连或运行时重启后，需要用新 ID 重新获取视图。
     * Endpoint 是无状态的 C ABI 包装，方法在编译期绑定。
     */
    template <class Endpoint>
    class RuntimeAdapter
    {
        uint32_t id;
        // 只复制小型参数结构并覆盖 clientId。载荷仍由调用方持有。
        template <class Options>
        Options bind(Options options) const
        {
            options.clientId = id;
            return options;
        }

      public:
        explicit RuntimeAdapter(uint32_t clientId) : id(clientId) {}
        uint32_t clientId() const { return id; }
        /** 等待状态属于当前运行时的主线程，也可能由另一条连接发起。 */
        bool isWaitingSync() const { return Endpoint().isInSyncWait(); }
        bool isFastChannel() const { return Endpoint().isFastChannel(id); }
        bool close() const { return Endpoint().closeClient(id); }
        /** 释放本端分配的独立回复或 overflow，不能用于回调参数或调用方提供的缓冲区。 */
        void free(const void *ptr) const { Endpoint().free(ptr); }

        uint64_t task(const runtime_task_options_t &options) const { return Endpoint().task(bind(options)); }
        uint64_t taskAsync(const runtime_task_options_t &options, runtime_task_callback_t cb = NULL,
                           void *user = NULL) const
        {
            return Endpoint().taskAsync(bind(options), cb, user);
        }
        runtime_envelope_t *taskSync(const runtime_task_options_t &options) const
        {
            return Endpoint().taskSync(bind(options));
        }
        /** 优先复用 out.data。若 out.overflow 非空，读取 out.reply 后须调用 free(out.overflow)。 */
        bool taskSync(const runtime_task_options_t &options, runtime_reply_buffer_t &out) const
        {
            return Endpoint().taskSync(bind(options), out);
        }

        uint64_t stream(const runtime_stream_options_t &options) const { return Endpoint().stream(bind(options)); }
        uint64_t streamAsync(const runtime_stream_options_t &options, runtime_stream_callback_t cb = NULL,
                             void *user = NULL) const
        {
            return Endpoint().streamAsync(bind(options), cb, user);
        }
        runtime_envelope_t *streamSync(const runtime_stream_options_t &options) const
        {
            return Endpoint().streamSync(bind(options));
        }

        bool event(const runtime_event_options_t &options) const { return Endpoint().event(bind(options)); }
        bool eventAsync(const runtime_event_options_t &options, runtime_event_callback_t cb = NULL,
                        void *user = NULL) const
        {
            return Endpoint().eventAsync(bind(options), cb, user);
        }
        runtime_envelope_t *eventSync(const runtime_event_options_t &options) const
        {
            return Endpoint().eventSync(bind(options));
        }

        /** 回复入站请求时沿用消息的 id 和 seq。每条消息只能成功回复一次。 */
        bool reply(const runtime_reply_options_t &options) const { return Endpoint().reply(bind(options)); }
        bool replyError(const runtime_reply_options_t &options) const { return Endpoint().replyError(bind(options)); }
        bool cancel(const runtime_cancel_options_t &options) const { return Endpoint().cancel(bind(options)); }
    };
} // namespace rapidlink
#endif
