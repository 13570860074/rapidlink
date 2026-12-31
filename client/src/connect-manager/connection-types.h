#ifndef RAPIDLINK_CLIENT_CONNECTION_TYPES_H
#define RAPIDLINK_CLIENT_CONNECTION_TYPES_H

#include <cstdint>
#include <functional>

/** 同步直通消费回调，仅允许匹配与拷贝，不得触发 JS 回调或重入 */
using DirectMessageFn = bool (*)(void *userData, uint32_t clientId, const uint8_t *data, uint32_t len);

/** 应用提供的调度回调，生命周期覆盖连接及其唤醒线程。 */
struct ConnectionDispatch
{
    /** 主线程与唤醒线程均可查询 */
    std::function<bool()> isWaitingSync;
    /** 仅在主线程退出本轮 poll 后派发，允许同步重入 */
    std::function<void()> flushPending;
};

#endif
