/**
 * RapidLink Host C++ 面向对象零开销薄封装（兼容 C++98 及以上标准，零 STL / 零堆分配）：
 * - 静态/直接链接模式：直接包含 "runtime-sdk.hpp"（自动引入 "runtime-sdk.h"）；
 * - 动态加载模式（VS2010 / VS2012 等）：先包含 "runtime-sdk-cpp.h" 再包含 "runtime-sdk.hpp"。
 */
#ifndef RAPIDLINK_RUNTIME_SDK_HPP
#define RAPIDLINK_RUNTIME_SDK_HPP

#if !defined(RAPIDLINK_RUNTIME_SDK_H) && !defined(RAPIDLINK_RUNTIME_SDK_CPP_H)
#include "runtime-sdk.h"
#endif

#include <stddef.h>
#include "runtime-adapter.hpp"

namespace rapidlink
{
    /** Runtime 宿主侧 C++ 面向对象薄封装（1:1 内联转发 C ABI 接口） */
    class RuntimeHost
    {
      public:
        RuntimeHost() {}
        typedef RuntimeAdapter<RuntimeHost> Adapter;
        /** 绑定本次连接的本地 ID。断连后丢弃该视图，重连时重新获取。 */
        Adapter adapter(uint32_t id) const { return Adapter(id); }
        bool isFastChannel(uint32_t id) const { return ::runtime_is_fast_channel(id) != 0; }

        /** 获取当前 Runtime C ABI 版本号 */
        uint32_t abiVersion() const { return ::runtime_abi_version(); }

        /** 获取当前 Envelope 通信协议版本号 */
        uint32_t envelopeVersion() const { return ::runtime_envelope_version(); }

        /** 查询当前宿主的运行信息快照（未启动时返回 NULL；返回值非 NULL 时用完须调用 free 释放） */
        runtime_host_info_t *hostInfo() const
        {
            runtime_host_info_t *info = NULL;
            return ::runtime_host_info(&info) == RUNTIME_SDK_TRUE ? info : NULL;
        }

        /** 查询当前宿主的运行信息快照（*outInfo 非 NULL 时用完须调用 free 释放） */
        bool hostInfo(runtime_host_info_t **outInfo) const { return ::runtime_host_info(outInfo) == RUNTIME_SDK_TRUE; }

        /** 查询本机所有存活宿主列表（outHosts 非空时用完须调用 free 释放） */
        bool listHosts(runtime_host_info_t **outHosts, uint32_t *outCount) const
        {
            return ::runtime_list_hosts(outHosts, outCount) == RUNTIME_SDK_TRUE;
        }

        /** 查询指定客户端身份快照（onOpen 与 onClose 回调内均有效；返回值非 NULL 时用完须调用 free 释放） */
        runtime_client_info_t *clientInfo(uint32_t clientId) const
        {
            runtime_client_info_t *info = NULL;
            return ::runtime_client_info(clientId, &info) == RUNTIME_SDK_TRUE ? info : NULL;
        }

        /** 查询指定客户端身份快照（*outInfo 非 NULL 时用完须调用 free 释放） */
        bool clientInfo(uint32_t clientId, runtime_client_info_t **outInfo) const
        {
            return ::runtime_client_info(clientId, outInfo) == RUNTIME_SDK_TRUE;
        }

        /** 查询当前所有在线已握手客户端身份列表（outClients 非空时用完须调用 free 释放） */
        bool listClients(runtime_client_info_t **outClients, uint32_t *outCount) const
        {
            return ::runtime_list_clients(outClients, outCount) == RUNTIME_SDK_TRUE;
        }

        /** 主动断开指定客户端连接并触发内部清理与 onClose 通知（原生平台支持跨线程调用以唤醒阻塞中的主线程同步等待） */
        bool closeClient(uint32_t clientId) const { return ::runtime_close_client(clientId) == RUNTIME_SDK_TRUE; }

        /** 启动运行时服务（接入平台原生主循环：Windows HWND_MESSAGE / macOS CFRunLoop） */
        bool init() const { return ::runtime_init(NULL) == RUNTIME_SDK_TRUE; }

        /** 按指定宿主信息启动运行时服务（接入平台原生主循环） */
        bool init(const runtime_init_options_t &options) const { return ::runtime_init(&options) == RUNTIME_SDK_TRUE; }

        /** 以【外部主循环托管模式】启动运行时服务（由宿主主线程调用 poll() 排空） */
        bool initExternal(runtime_wakeup_callback_t onWakeup = NULL, void *userData = NULL) const
        {
            return ::runtime_init_external(NULL, onWakeup, userData) == RUNTIME_SDK_TRUE;
        }

        /** 按指定宿主信息以【外部主循环托管模式】启动运行时服务（由宿主主线程调用 poll() 排空） */
        bool initExternal(const runtime_init_options_t &options, runtime_wakeup_callback_t onWakeup = NULL,
                          void *userData = NULL) const
        {
            return ::runtime_init_external(&options, onWakeup, userData) == RUNTIME_SDK_TRUE;
        }

        /** 停止并销毁运行时服务（清空全部已注册监听） */
        void destroy() const { ::runtime_destroy(); }

        /** 【外部托管模式】在主线程非阻塞排空一次就绪事件；有活动时返回 true */
        bool poll() const { return ::runtime_poll() == RUNTIME_SDK_TRUE; }

        /** 查询当前主线程是否正在执行同步阻塞等待（taskSync / streamSync / eventSync） */
        bool isInSyncWait() const { return ::runtime_is_in_sync_wait() == RUNTIME_SDK_TRUE; }

        /** 释放 taskSync / streamSync / eventSync / eventEnvelopes / hostInfo / listHosts 返回的内存 */
        void free(const void *ptr) const { ::runtime_free(ptr); }

        /** 发送单向任务（不等待回复），成功返回非零任务 id，失败返回 0 */
        uint64_t task(const runtime_task_options_t &options) const { return ::runtime_task(&options); }

        /** 异步发送任务并通过 callback 接收回复（callback 为 NULL 时落入 onReply）；成功返回非零任务 id，失败返回 0 */
        uint64_t taskAsync(const runtime_task_options_t &options, runtime_task_callback_t callback = NULL,
                           void *userData = NULL) const
        {
            return ::runtime_async_task(&options, callback, userData);
        }

        /** out 清零时接收独立回复，也可提供 data 和 capacity。读完用 free 释放非空的 overflow。 */
        bool taskSync(const runtime_task_options_t &options, runtime_reply_buffer_t &out) const
        {
            return ::runtime_sync_task(&options, &out) == RUNTIME_SDK_TRUE;
        }

        /** 不传缓冲区时返回独立回复，调用方读完后用 free 释放。 */
        runtime_envelope_t *taskSync(const runtime_task_options_t &options) const
        {
            runtime_reply_buffer_t out = {};
            return taskSync(options, out) ? out.overflow : NULL;
        }

        /** 发送流消息（不等待回复），成功返回流 id，失败返回 0 */
        uint64_t stream(const runtime_stream_options_t &options) const { return ::runtime_stream(&options); }

        /** 异步发送流消息并通过 callback 接收回复（callback 为 NULL 时落入 onReply） */
        bool streamAsync(const runtime_stream_options_t &options, runtime_stream_callback_t callback = NULL,
                         void *userData = NULL) const
        {
            return ::runtime_async_stream(&options, callback, userData) == RUNTIME_SDK_TRUE;
        }

        /** 同步发送流消息并等待回复（仅主线程调用；返回值非 NULL 时用完须调用 free 释放） */
        runtime_envelope_t *streamSync(const runtime_stream_options_t &options) const
        {
            runtime_envelope_t *reply = NULL;
            return ::runtime_sync_stream(&options, &reply) == RUNTIME_SDK_TRUE ? reply : NULL;
        }

        /** 同步发送流消息并等待回复（仅主线程调用；outReply 可为 NULL，*outReply 非 NULL 时用完须调用 free 释放） */
        bool streamSync(const runtime_stream_options_t &options, runtime_envelope_t **outReply) const
        {
            return ::runtime_sync_stream(&options, outReply) == RUNTIME_SDK_TRUE;
        }

        /** 单向触发指定事件订阅（不等待回复） */
        bool event(const runtime_event_options_t &options) const
        {
            return ::runtime_event(&options) == RUNTIME_SDK_TRUE;
        }

        /** 异步触发指定事件订阅并通过 callback 接收回复（callback 为 NULL 时落入 onReply） */
        bool eventAsync(const runtime_event_options_t &options, runtime_event_callback_t callback = NULL,
                        void *userData = NULL) const
        {
            return ::runtime_async_event(&options, callback, userData) == RUNTIME_SDK_TRUE;
        }

        /** 同步触发指定事件订阅并等待回复（仅主线程调用；返回值非 NULL 时用完须调用 free 释放） */
        runtime_envelope_t *eventSync(const runtime_event_options_t &options) const
        {
            runtime_envelope_t *reply = NULL;
            return ::runtime_sync_event(&options, &reply) == RUNTIME_SDK_TRUE ? reply : NULL;
        }

        /** 同步触发指定事件订阅并等待回复（仅主线程调用；outReply 可为 NULL，*outReply 非 NULL 时用完须调用 free 释放）
         */
        bool eventSync(const runtime_event_options_t &options, runtime_envelope_t **outReply) const
        {
            return ::runtime_sync_event(&options, outReply) == RUNTIME_SDK_TRUE;
        }

        /** 查询指定事件的当前活跃订阅数（flag=0 返回全部事件总数） */
        uint32_t eventCount(uint32_t flag = 0U) const { return ::runtime_event_count(flag); }

        /** 查询指定 flag 的全部事件订阅快照（flag=0 返回全部；outItems 非空时用完须调用 free 释放） */
        bool eventEnvelopes(uint32_t flag, runtime_event_item_t **outItems, uint32_t *outCount) const
        {
            return ::runtime_event_envelopes(flag, outItems, outCount) == RUNTIME_SDK_TRUE;
        }

        /** 回复客户端发来的任务、流或事件消息 */
        bool reply(const runtime_reply_options_t &options) const
        {
            return ::runtime_reply(&options) == RUNTIME_SDK_TRUE;
        }

        /** 以 ERROR 控制位回复客户端发来的任务、流或事件消息 */
        bool replyError(const runtime_reply_options_t &options) const
        {
            return ::runtime_reply_error(&options) == RUNTIME_SDK_TRUE;
        }

        /** 取消正在进行的任务或流 */
        bool cancel(const runtime_cancel_options_t &options) const
        {
            return ::runtime_cancel(&options) == RUNTIME_SDK_TRUE;
        }

        /** 注册监听回调表，成功返回非零监听 id，失败返回 0 */
        uint32_t on(const runtime_callbacks_t &callbacks) const { return ::runtime_on(&callbacks); }

        /** 按监听 id 移除已注册的监听回调 */
        bool off(uint32_t listenerId) const { return ::runtime_off(listenerId) == RUNTIME_SDK_TRUE; }
    };

    /** RuntimeHost 简短类型别名 */
    typedef RuntimeHost Host;

    /** 获取全局无状态 RuntimeHost 单例引用 */
    inline const RuntimeHost &host()
    {
        static const RuntimeHost s_instance;
        return s_instance;
    }
} // namespace rapidlink

#endif
