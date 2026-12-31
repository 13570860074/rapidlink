#ifndef RAPIDLINK_CLIENT_SDK_HPP
#define RAPIDLINK_CLIENT_SDK_HPP
#include "client-sdk.h"
#include "runtime-adapter.hpp"
#include <algorithm>
#include <map>
#include <vector>

namespace rapidlink
{
    /** 无状态 C++ 包装。多个实例共享同一动态库的初始化线程和连接表。 */
    class RuntimeClient
    {
        // Adapter 只是连接视图。所有视图共享一份随原生监听器销毁的回调表。
        struct SubscriptionHooks
        {
            typedef std::pair<uint32_t, uint64_t> Key;
            struct Listener
            {
                uint64_t handle;
                runtime_event_callback_t fn;
                void *user;
            };
            typedef std::vector<Listener> Group;
            typedef std::map<Key, Group> Groups;
            uint32_t listenerId;
            Groups groups;
            std::map<uint64_t, Key> handles;

            static SubscriptionHooks *&current()
            {
                static SubscriptionHooks *table = NULL;
                return table;
            }

            static void RUNTIME_SDK_CALL dispose(void *data)
            {
                // 退订回调内可能又创建了新表，旧派发快照只负责释放旧表。
                if (current() == data)
                {
                    current() = NULL;
                }
                delete static_cast<SubscriptionHooks *>(data);
            }

            // 注销可能立即触发 dispose，之后不得再访问自身。
            void releaseIfIdle()
            {
                if (groups.empty() && current() == this)
                {
                    current() = NULL;
                    if (!rl_client_off(listenerId))
                    {
                        current() = this;
                    }
                }
            }

            void drop(Groups::iterator it)
            {
                const Group &items = it->second;
                for (size_t i = 0; i < items.size(); ++i)
                {
                    handles.erase(items[i].handle);
                }
                groups.erase(it);
            }

            static void RUNTIME_SDK_CALL close(void *data, uint32_t id)
            {
                SubscriptionHooks &table = *static_cast<SubscriptionHooks *>(data);
                Groups::iterator it = table.groups.lower_bound(Key(id, 0));
                while (it != table.groups.end() && it->first.first == id)
                {
                    table.drop(it++);
                }
                table.releaseIfIdle();
            }

            static void RUNTIME_SDK_CALL dispatch(void *data, uint32_t id, const runtime_envelope_t *message)
            {
                SubscriptionHooks &table = *static_cast<SubscriptionHooks *>(data);
                Groups::iterator it = table.groups.find(Key(id, message->id));
                if (it == table.groups.end())
                {
                    return;
                }
                if (message->ctrl & RUNTIME_CTRL_END)
                {
                    table.drop(it);
                    table.releaseIfIdle();
                }
                else
                {
                    // 业务回调可重入或退订。常见的小组只在栈上保留快照，不逐帧申请堆内存。
                    const Group &items = it->second;
                    const size_t count = items.size();
                    Listener local[8];
                    Group overflow;
                    const Listener *snapshot = local;
                    if (count <= sizeof(local) / sizeof(local[0]))
                    {
                        std::copy(items.begin(), items.end(), local);
                    }
                    else
                    {
                        overflow = items;
                        snapshot = &overflow.front();
                    }
                    for (size_t i = 0; i < count; ++i)
                    {
                        try
                        {
                            snapshot[i].fn(snapshot[i].user, id, message);
                        }
                        catch (...)
                        {
                            // 一个处理器抛错不能截断本轮派发。
                        }
                    }
                }
                if (message->ctrl & RUNTIME_CTRL_EXPECT_REPLY)
                {
                    // 若业务回调已回复或取消，运行时会拒绝重复回执。
                    runtime_reply_options_t reply = {id, message->id, message->seq, 0, NULL};
                    rl_client_reply(&reply);
                }
            }

            static SubscriptionHooks *ensure()
            {
                if (!current())
                {
                    SubscriptionHooks *table = new SubscriptionHooks();
                    runtime_callbacks_t cb = {};
                    cb.size = sizeof(cb);
                    cb.userData = table;
                    cb.onEvent = dispatch;
                    cb.onClose = close;
                    cb.onDispose = dispose;
                    table->listenerId = rl_client_on(&cb);
                    if (!table->listenerId)
                    {
                        delete table;
                        return NULL;
                    }
                    current() = table;
                }
                return current();
            }

            uint64_t add(const Key &key, runtime_event_callback_t fn, void *user)
            {
                static uint64_t nextHandle = 0;
                const Listener entry = {nextHandle += 2, fn, user};
                handles.insert(std::make_pair(entry.handle, key));
                try
                {
                    groups[key].push_back(entry);
                }
                catch (...)
                {
                    handles.erase(entry.handle);
                    throw;
                }
                return entry.handle;
            }

            bool remove(uint32_t id, uint64_t handle)
            {
                std::map<uint64_t, Key>::iterator ref = handles.find(handle);
                if (ref == handles.end() || ref->second.first != id)
                {
                    return false;
                }
                runtime_event_options_t options = {id, ref->second.second, 0, NULL};
                if (!rl_client_unsubscribe(&options))
                {
                    return false;
                }
                Groups::iterator it = groups.find(ref->second);
                Group &items = it->second;
                for (Group::iterator pos = items.begin(); pos != items.end(); ++pos)
                {
                    if (pos->handle == handle)
                    {
                        items.erase(pos);
                        break;
                    }
                }
                handles.erase(ref);
                if (items.empty())
                {
                    groups.erase(it);
                    releaseIfIdle();
                }
                return true;
            }
        };

      public:
        /** Client 在通用连接操作之外还可以向宿主订阅和退订事件。 */
        class Adapter : public RuntimeAdapter<RuntimeClient>
        {
          public:
            explicit Adapter(uint32_t id) : RuntimeAdapter<RuntimeClient>(id) {}
            uint64_t subscribe(runtime_task_options_t options) const
            {
                options.clientId = clientId();
                return rl_client_subscribe(&options);
            }
            /** 返回独立的本地句柄。user 应保持有效至正在派发的回调快照执行完毕。 */
            uint64_t subscribe(runtime_task_options_t options, runtime_event_callback_t fn, void *user = NULL) const
            {
                const uint64_t eventId = fn ? subscribe(options) : 0;
                if (!eventId)
                {
                    return 0;
                }
                try
                {
                    SubscriptionHooks *hooks = SubscriptionHooks::ensure();
                    if (hooks)
                    {
                        return hooks->add(SubscriptionHooks::Key(clientId(), eventId), fn, user);
                    }
                }
                catch (...)
                {
                    // 本地登记失败时还原刚才取得的原生订阅引用。
                }
                runtime_event_options_t rollback = {clientId(), eventId, 0, NULL};
                rl_client_unsubscribe(&rollback);
                return 0;
            }

            bool unsubscribe(uint64_t handle) const
            {
                if (handle & 1)
                {
                    runtime_event_options_t options = {clientId(), handle, 0, NULL};
                    return rl_client_unsubscribe(&options) != 0;
                }
                SubscriptionHooks *hooks = SubscriptionHooks::current();
                return hooks && hooks->remove(clientId(), handle);
            }

            /** 同一个函数可在多条订阅中登记，按函数退订时移除本连接的全部匹配项。 */
            bool unsubscribe(runtime_event_callback_t fn) const
            {
                SubscriptionHooks *hooks = SubscriptionHooks::current();
                if (!hooks || !fn)
                {
                    return false;
                }
                std::vector<uint64_t> matches;
                SubscriptionHooks::Groups::iterator it =
                    hooks->groups.lower_bound(SubscriptionHooks::Key(clientId(), 0));
                for (; it != hooks->groups.end() && it->first.first == clientId(); ++it)
                {
                    const SubscriptionHooks::Group &items = it->second;
                    for (size_t i = 0; i < items.size(); ++i)
                    {
                        if (items[i].fn == fn)
                        {
                            matches.push_back(items[i].handle);
                        }
                    }
                }
                bool removed = false;
                for (size_t i = 0; i < matches.size(); ++i)
                {
                    removed |= unsubscribe(matches[i]);
                }
                return removed;
            }

            bool unsubscribe(runtime_event_options_t options) const
            {
                options.clientId = clientId();
                return rl_client_unsubscribe(&options) != 0;
            }
        };

        /** 仅在连接存活时使用，销毁此视图不会关闭连接。 */
        Adapter adapter(uint32_t id) const { return Adapter(id); }
        uint32_t abiVersion() const { return rl_client_abi_version(); }
        uint32_t envelopeVersion() const { return rl_client_envelope_version(); }

        /** wake 可由后台线程触发，只应通知初始化线程执行 poll。 */
        bool initExternal(runtime_wakeup_callback_t wake = NULL, void *user = NULL) const
        {
            return rl_client_init_external(wake, user) != 0;
        }
        bool poll() const { return rl_client_poll() != 0; }
        void destroy() const { rl_client_destroy(); }
        bool listHosts(runtime_host_info_t **items, uint32_t *count) const
        {
            return rl_client_list_hosts(items, count) != 0;
        }

        /** true 表示已受理。握手结果由 fn 交付，失败或销毁时连接 ID 为 0。 */
        bool connect(uint32_t port, rl_client_connect_fn fn, void *user = NULL, const uint8_t *metadata = NULL,
                     uint32_t size = 0) const
        {
            return rl_client_connect(port, metadata, size, fn, user) != 0;
        }

        /** 获取已连接宿主的独立快照，读完后调用 free。 */
        runtime_host_info_t *hostInfo(uint32_t id) const
        {
            runtime_host_info_t *out = NULL;
            return rl_client_host_info(id, &out) ? out : NULL;
        }
        bool closeClient(uint32_t id) const { return rl_client_close(id) != 0; }
        bool isFastChannel(uint32_t id) const { return rl_client_is_fast_channel(id) != 0; }
        bool isInSyncWait() const { return rl_client_is_in_sync_wait() != 0; }
        /** 释放 taskSync / streamSync / eventSync / hostInfo / listHosts 返回的内存 */
        void free(const void *ptr) const { ::rl_client_free(ptr); }

        /** 发送单向任务（不等待回复），成功返回非零任务 id，失败返回 0 */
        uint64_t task(const runtime_task_options_t &options) const { return ::rl_client_task(&options); }

        /** 异步发送任务并通过 callback 接收回复（callback 为 NULL 时落入 onReply）；成功返回非零任务 id，失败返回 0 */
        uint64_t taskAsync(const runtime_task_options_t &options, runtime_task_callback_t callback = NULL,
                           void *userData = NULL) const
        {
            return ::rl_client_async_task(&options, callback, userData);
        }

        /** out 清零时接收独立回复，也可提供 data 和 capacity。读完用 free 释放非空的 overflow。 */
        bool taskSync(const runtime_task_options_t &options, runtime_reply_buffer_t &out) const
        {
            return ::rl_client_sync_task(&options, &out) == RUNTIME_SDK_TRUE;
        }

        /** 不传缓冲区时返回独立回复，调用方读完后用 free 释放。 */
        runtime_envelope_t *taskSync(const runtime_task_options_t &options) const
        {
            runtime_reply_buffer_t out = {};
            return taskSync(options, out) ? out.overflow : NULL;
        }

        /** 发送流消息（不等待回复），成功返回流 id，失败返回 0 */
        uint64_t stream(const runtime_stream_options_t &options) const { return ::rl_client_stream(&options); }

        /** 异步发送流消息并通过 callback 接收回复（callback 为 NULL 时落入 onReply） */
        bool streamAsync(const runtime_stream_options_t &options, runtime_stream_callback_t callback = NULL,
                         void *userData = NULL) const
        {
            return ::rl_client_async_stream(&options, callback, userData) == RUNTIME_SDK_TRUE;
        }

        /** 同步发送流消息并等待回复（仅主线程调用；返回值非 NULL 时用完须调用 free 释放） */
        runtime_envelope_t *streamSync(const runtime_stream_options_t &options) const
        {
            runtime_envelope_t *reply = NULL;
            return ::rl_client_sync_stream(&options, &reply) == RUNTIME_SDK_TRUE ? reply : NULL;
        }

        /** 同步发送流消息并等待回复（仅主线程调用；outReply 可为 NULL，*outReply 非 NULL 时用完须调用 free 释放） */
        bool streamSync(const runtime_stream_options_t &options, runtime_envelope_t **outReply) const
        {
            return ::rl_client_sync_stream(&options, outReply) == RUNTIME_SDK_TRUE;
        }

        /** 单向触发指定事件订阅（不等待回复） */
        bool event(const runtime_event_options_t &options) const
        {
            return ::rl_client_event(&options) == RUNTIME_SDK_TRUE;
        }

        /** 异步触发指定事件订阅并通过 callback 接收回复（callback 为 NULL 时落入 onReply） */
        bool eventAsync(const runtime_event_options_t &options, runtime_event_callback_t callback = NULL,
                        void *userData = NULL) const
        {
            return ::rl_client_async_event(&options, callback, userData) == RUNTIME_SDK_TRUE;
        }

        /** 同步触发指定事件订阅并等待回复（仅主线程调用；返回值非 NULL 时用完须调用 free 释放） */
        runtime_envelope_t *eventSync(const runtime_event_options_t &options) const
        {
            runtime_envelope_t *reply = NULL;
            return ::rl_client_sync_event(&options, &reply) == RUNTIME_SDK_TRUE ? reply : NULL;
        }

        /** 同步触发指定事件订阅并等待回复（仅主线程调用；outReply 可为 NULL，*outReply 非 NULL 时用完须调用 free 释放）
         */
        bool eventSync(const runtime_event_options_t &options, runtime_envelope_t **outReply) const
        {
            return ::rl_client_sync_event(&options, outReply) == RUNTIME_SDK_TRUE;
        }

        /** 回复宿主发来的任务、流或事件消息 */
        bool reply(const runtime_reply_options_t &options) const
        {
            return ::rl_client_reply(&options) == RUNTIME_SDK_TRUE;
        }

        /** 以 ERROR 控制位回复宿主发来的任务、流或事件消息 */
        bool replyError(const runtime_reply_options_t &options) const
        {
            return ::rl_client_reply_error(&options) == RUNTIME_SDK_TRUE;
        }

        /** 取消正在进行的任务或流 */
        bool cancel(const runtime_cancel_options_t &options) const
        {
            return ::rl_client_cancel(&options) == RUNTIME_SDK_TRUE;
        }

        /** 注册监听回调表，成功返回非零监听 id，失败返回 0 */
        uint32_t on(const runtime_callbacks_t &callbacks) const { return ::rl_client_on(&callbacks); }

        /** 按监听 id 移除已注册的监听回调 */
        bool off(uint32_t listenerId) const { return ::rl_client_off(listenerId) == RUNTIME_SDK_TRUE; }
    };

} // namespace rapidlink
#endif
