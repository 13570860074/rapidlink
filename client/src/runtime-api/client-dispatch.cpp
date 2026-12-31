#include "task/task-manager.h"
#include "task-platform.h"
#include "event-manager/event-manager.h"
#include "task/spin-pause.h"
#include <chrono>
#include <thread>

namespace rapidlink
{
    void FTaskManager::attachTransport()
    {
        auto *events = Application::instance()->eventManager();
        // Client 的握手事件只带协商结果，完整宿主信息由 Client API 单独保存。
        auto open = +[](void *user, uint32_t id, uint32_t version, bool syncFlag) {
            FClientRecord record;
            record.clientId = id;
            record.envelopeProtoVersion = version;
            record.syncFlag = syncFlag;
            onConnectOpenEvent(user, &record);
        };
        events->on(kHostBridge_Open, reinterpret_cast<void *>(open), this);
        events->on(kHostBridge_Close, reinterpret_cast<void *>(&onConnectCloseEvent), this);
        events->on(kHostBridge_RecvMsg, reinterpret_cast<void *>(&onConnectRecvMsgEvent), this);
    }

    bool FTaskManager::sync(FSyncContext &ctx)
    {
        constexpr size_t kWaitPollBatchSize = 256U;
        constexpr unsigned kClockSampleInterval = 64U;
        constexpr auto kIdleDelay = std::chrono::microseconds(500);
        auto *connections = Application::instance()->connectManager();
        // 只在槽位内匹配栈顶回复。其他消息按顺序入队，退出 poll 后才进入业务层。
        auto consumeDirectReply = +[](void *user, uint32_t id, const uint8_t *bytes, uint32_t len) {
            auto *self = static_cast<FTaskManager *>(user);
            auto *level = self->m_syncCalls.top();
            if (!level || level->clientId != id || level->done || level->replyOrder ||
                self->m_hasInboundFrames.load() || self->m_hasPendingCloses.load())
            {
                return false;
            }
            envelope_t frame = {};
            if (!envelope_decode(bytes, len, &frame) || frame.version != self->envelopeVersion(id) ||
                frame.type != ENVELOPE_MESSAGE_RESPONSE || frame.id != level->id || frame.seq != level->seq)
            {
                return false;
            }
            level->complete(frame);
            return true;
        };
        unsigned spins = 0;
        using Clock = std::chrono::steady_clock;
        Clock::time_point deadline{};
        while (!ctx.done && !m_stopping)
        {
            if (hasPendingInbound())
            {
                drainQueues();
                if (ctx.done || m_stopping)
                {
                    break;
                }
                spins = 0;
            }
            if (connections->poll(kWaitPollBatchSize, consumeDirectReply, this))
            {
                spins = 0;
                continue;
            }
            spinPause();
            // 每 64 次空轮询才读时钟。收到新帧就重新计时，持续空闲才短暂休眠。
            if (++spins % kClockSampleInterval == 0)
            {
                const auto now = Clock::now();
                if (spins == kClockSampleInterval)
                {
                    deadline = now + kIdleDelay;
                }
                else if (now >= deadline)
                {
                    std::this_thread::sleep_for(kIdleDelay);
                }
            }
        }
        return ctx.ok;
    }
} // namespace rapidlink
