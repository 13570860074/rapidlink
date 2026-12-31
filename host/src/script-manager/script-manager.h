#ifndef FSCRIPT_MANAGER_H
#define FSCRIPT_MANAGER_H

#include "envelope.h"
#include <cstdint>

namespace rapidlink
{
    class FReply;
    class FTask;

    /** 脚本控制面管理器：按控制帧 flag 路由并处理客户端发来的内部协议控制请求 */
    class FScriptManager
    {
      public:
        FScriptManager() = default;
        ~FScriptManager() = default;

        FScriptManager(const FScriptManager &) = delete;
        FScriptManager &operator=(const FScriptManager &) = delete;

        void onInit();

        /** 处理脚本发来的内部控制请求；命中 core 控制任务并消费时返回 true */
        bool onRequest(uint32_t clientId, const envelope_t *envelope);

      private:
        bool parseRequest(uint32_t clientId, const envelope_t &request, FTask &task);
        void handleQueryHostInfo(uint32_t clientId, const envelope_t &envelope);
        void handleCreateFastChannel(uint32_t clientId, const envelope_t &envelope);
        void handleCloseFastChannel(uint32_t clientId, const envelope_t &envelope);
        /** 解析失败时传入空指针，按相同的 id、seq 和调用链发送错误回复。 */
        bool sendReply(uint32_t clientId, const envelope_t &request, const FReply *reply);
    };
} // namespace rapidlink

#endif
