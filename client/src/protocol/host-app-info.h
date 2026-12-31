#ifndef RAPIDLINK_CLIENT_HOST_APP_INFO_H
#define RAPIDLINK_CLIENT_HOST_APP_INFO_H

#include "protocol/host-info.h"

/** 初始化前尚未协商 Envelope 版本，syncFlag 只属于当前连接。 */
struct HostAppInfo : rapidlink::HostRecord
{
    HostAppInfo() { envelopeProtoVersion = 0U; }

    bool syncFlag = false;
};

#endif
