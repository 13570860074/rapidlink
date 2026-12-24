#ifndef FSCRIPT_MANAGER_H
#define FSCRIPT_MANAGER_H

#include "envelope.h"
#include "task-manager/task.h"
#include <cstdint>
#include <memory>
#include <unordered_map>

namespace runtime
{

/** 脚本控制面管理器：注册并按任务类的 kFlag 路由客户端发来的内部控制任务 */
class FScriptManager
{
public:
    FScriptManager() = default;
    ~FScriptManager() = default;

    FScriptManager(const FScriptManager &) = delete;
    FScriptManager &operator=(const FScriptManager &) = delete;

    /** 初始化并注册 task-manager/core 下的全部核心控制任务类 */
    void onInit();

    /** 注册一个内部控制任务实例 */
    void registerTask(std::unique_ptr<FTask> task);

    /** 处理脚本发来的内部控制请求；命中 core 任务并消费时返回 true */
    bool onRequest(uint32_t clientId, envelope_t *envelope);

private:
    std::unordered_map<uint32_t, std::unique_ptr<FTask>> m_tasks;
};
} // namespace runtime

#endif
