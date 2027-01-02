#pragma once
#include "dispatch/runtime-internal.h"
#include <algorithm>
#include <cstring>
#include <exception>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace rapidlink
{
    /** 每个运行时持有自己的监听表。注册和注销时复制列表，派发时只保留当前快照。 */
    class ListenerRegistry
    {
        using ErrorFn = runtime_sdk_bool_t(RUNTIME_SDK_CALL *)(const runtime_reply_options_t *);
        ErrorFn replyError;

        /** 最后一个派发快照释放后才能销毁 userData，允许监听器在回调中注销自身。 */
        struct FListenerEntry
        {
            uint32_t id = 0U;
            runtime_callbacks_t callbacks = {};

            ~FListenerEntry()
            {
                if (this->callbacks.onDispose != nullptr)
                {
                    try
                    {
                        FRuntimeActiveScope activeScope;
                        this->callbacks.onDispose(this->callbacks.userData);
                    }
                    catch (...)
                    {
                        // 释放回调不能让异常穿过析构函数或 C ABI。
                    }
                }
            }
        };
        using ListenerList = std::vector<std::shared_ptr<FListenerEntry>>;
        using Snapshot = std::shared_ptr<const ListenerList>;
        Snapshot listeners;
        uint32_t nextListenerId = 1U;
        uint32_t m_dispatchDepth = 0U;
        std::vector<Snapshot> m_deferredRelease;

        template <typename TFn>
        void dispatchListeners(TFn &&invoke)
        {
            const ListenerList *list = listeners.get();
            if (list == nullptr)
            {
                return;
            }
            struct FDispatchGuard
            {
                ListenerRegistry *self;
                ~FDispatchGuard()
                {
                    if (--self->m_dispatchDepth == 0U && !self->m_deferredRelease.empty())
                    {
                        self->m_deferredRelease.clear();
                    }
                }
            } guard{this};
            ++this->m_dispatchDepth;
            for (size_t i = 0U; i < list->size(); ++i)
            {
                try
                {
                    invoke((*list)[i]->callbacks);
                }
                catch (...)
                {
                    // 单个监听器抛错不能中断这一轮的其余通知。
                }
            }
        }

        using ConnectionCallbackMember = decltype(&runtime_callbacks_t::onOpen);
        using EnvelopeCallbackMember = decltype(&runtime_callbacks_t::onTask);

      public:
        explicit ListenerRegistry(ErrorFn error) : replyError(error) {}

        bool empty() const { return !listeners; }

        /** 立即停止新派发。调用方可延长旧快照的寿命，直到本轮销毁工作结束。 */
        Snapshot detach()
        {
            if (this->m_dispatchDepth > 0U && this->listeners)
            {
                this->m_deferredRelease.push_back(this->listeners);
            }
            return std::move(listeners);
        }

        void dispatchConnection(uint32_t clientId, ConnectionCallbackMember member)
        {
            dispatchListeners([=](const runtime_callbacks_t &callbacks) {
                if (const auto fn = callbacks.*member)
                {
                    fn(callbacks.userData, clientId);
                }
            });
        }

        /** 只在 SDK 边界生成业务视图。所有监听器共用本轮借用的载荷，返回后不得保存指针。 */
        void dispatchEnvelope(uint32_t clientId, const envelope_t *envelope, EnvelopeCallbackMember member)
        {
            if (!envelope)
            {
                return;
            }
            const auto message = runtime_message_view(*envelope);
            bool handled = false;
            bool hasError = false;
            std::string errorMessage;
            // 先让本轮所有监听器处理消息，只记录第一个异常。
            dispatchListeners([&](const runtime_callbacks_t &callbacks) {
                const auto fn = callbacks.*member;
                if (!fn)
                {
                    return;
                }
                handled = true;
                try
                {
                    fn(callbacks.userData, clientId, &message);
                }
                catch (const std::exception &e)
                {
                    if (!hasError)
                    {
                        hasError = true;
                        errorMessage = e.what() != nullptr ? e.what() : "Unhandled runtime exception";
                    }
                }
                catch (...)
                {
                    if (!hasError)
                    {
                        hasError = true;
                        errorMessage = "Unhandled runtime exception";
                    }
                }
            });

            // 另一监听器可能已经回复或取消，此时 replyInbound 会拒绝重复回包。
            if ((envelope->ctrl & ENVELOPE_CTRL_EXPECT_REPLY) && (!handled || hasError))
            {
                if (!handled)
                {
                    errorMessage = "No handler registered";
                }
                runtime_reply_options_t errOpts = {};
                errOpts.clientId = clientId;
                errOpts.taskId = envelope->id;
                errOpts.seq = envelope->seq;
                errOpts.payloadLen = static_cast<uint32_t>(errorMessage.size());
                errOpts.payload = reinterpret_cast<const uint8_t *>(errorMessage.data());
                replyError(&errOpts);
            }
        }

        uint32_t add(const runtime_callbacks_t *callbacks)
        {
            if (callbacks == nullptr || callbacks->size < sizeof(uint32_t))
            {
                return 0U;
            }

            // 只读取调用方声明的字节范围，未提供的回调槽位保持为空。
            runtime_callbacks_t normalized = {};
            const size_t copyBytes = std::min(static_cast<size_t>(callbacks->size), sizeof(runtime_callbacks_t));
            std::memcpy(&normalized, callbacks, copyBytes);
            normalized.size = static_cast<uint32_t>(sizeof(runtime_callbacks_t));

            if (normalized.onOpen == nullptr && normalized.onClose == nullptr && normalized.onTask == nullptr &&
                normalized.onStream == nullptr && normalized.onEvent == nullptr && normalized.onCancel == nullptr &&
                normalized.onReply == nullptr)
            {
                return 0U;
            }

            try
            {
                auto entry = std::make_shared<FListenerEntry>();

                uint32_t id = nextListenerId++;
                if (id == 0U)
                {
                    id = nextListenerId++;
                }
                entry->id = id;

                auto updated =
                    listeners ? std::make_shared<ListenerList>(*listeners) : std::make_shared<ListenerList>();
                updated->push_back(std::move(entry));
                // 容器分配成功后才接管 userData。失败的注册不能触发 onDispose。
                updated->back()->callbacks = normalized;
                if (this->m_dispatchDepth > 0U && this->listeners)
                {
                    this->m_deferredRelease.push_back(this->listeners);
                }
                listeners = std::move(updated);
                return id;
            }
            catch (...)
            {
                return 0U;
            }
        }

        runtime_sdk_bool_t remove(uint32_t listenerId)
        {
            if (listenerId == 0U || !listeners)
            {
                return RUNTIME_SDK_FALSE;
            }

            try
            {
                auto updated = std::make_shared<ListenerList>();
                updated->reserve(listeners->size());
                bool removed = false;
                for (const auto &entry : *listeners)
                {
                    if (entry->id == listenerId)
                    {
                        removed = true;
                        continue;
                    }
                    updated->push_back(std::move(entry));
                }
                if (!removed)
                {
                    return RUNTIME_SDK_FALSE;
                }
                if (this->m_dispatchDepth > 0U && this->listeners)
                {
                    this->m_deferredRelease.push_back(this->listeners);
                }
                listeners = updated->empty() ? nullptr : std::move(updated);
                return RUNTIME_SDK_TRUE;
            }
            catch (...)
            {
                return RUNTIME_SDK_FALSE;
            }
        }
    };
} // namespace rapidlink
