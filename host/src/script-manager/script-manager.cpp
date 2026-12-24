#include "script-manager.h"
#include "task-manager/core/close-fast-channel-task.h"
#include "task-manager/core/create-fast-channel-task.h"
#include "task-manager/core/query-host-info-task.h"
#include <utility>

namespace runtime
{

void FScriptManager::onInit()
{
    this->m_tasks.clear();
    this->registerTask(std::unique_ptr<FTask>(new FQueryHostInfoTask()));
    this->registerTask(std::unique_ptr<FTask>(new FCreateFastChannelTask()));
    this->registerTask(std::unique_ptr<FTask>(new FCloseFastChannelTask()));
}

void FScriptManager::registerTask(std::unique_ptr<FTask> task)
{
    if (!task)
    {
        return;
    }
    const uint32_t taskFlag = task->flag();
    this->m_tasks[taskFlag] = std::move(task);
}

bool FScriptManager::onRequest(uint32_t clientId, envelope_t *envelope)
{
    if (envelope == NULL)
    {
        return false;
    }
    const auto it = this->m_tasks.find(envelope->flag);
    if (it == this->m_tasks.end() || !it->second)
    {
        return false;
    }
    it->second->implement(clientId, envelope);
    return true;
}

} // namespace runtime
