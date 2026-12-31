#pragma once
#include "dispatch/abi.h"
#include "protocol/host-info.h"
#include "protocol/runtime-types.h"
#include <cstdlib>
#include <cstring>

namespace rapidlink
{
    inline runtime_sdk_bool_t copyHostList(const std::vector<HostRecord> &records, runtime_host_info_t **outHosts,
                                           uint32_t *outCount)
    {
        *outHosts = nullptr;
        *outCount = 0;
        if (records.size() > SIZE_MAX / sizeof(runtime_host_info_t) || records.size() > UINT32_MAX)
            return RUNTIME_SDK_FALSE;
        if (records.empty())
        {
            return RUNTIME_SDK_TRUE;
        }

        size_t totalBytes = records.size() * sizeof(runtime_host_info_t);
        for (size_t i = 0U; i < records.size(); ++i)
        {
            if (records[i].hostType.size() >= SIZE_MAX - totalBytes)
                return RUNTIME_SDK_FALSE;
            totalBytes += records[i].hostType.size() + 1U;
            if (records[i].metadata.size() > SIZE_MAX - totalBytes)
                return RUNTIME_SDK_FALSE;
            totalBytes += records[i].metadata.size();
        }

        uint8_t *block = static_cast<uint8_t *>(std::malloc(totalBytes));
        if (block == NULL)
        {
            return RUNTIME_SDK_FALSE;
        }
        std::memset(block, 0, totalBytes);

        runtime_host_info_t *items = reinterpret_cast<runtime_host_info_t *>(block);
        uint8_t *cursor = block + records.size() * sizeof(runtime_host_info_t);

        for (size_t i = 0U; i < records.size(); ++i)
        {
            const rapidlink::HostRecord &rec = records[i];
            items[i].hostPort = rec.hostPort;
            items[i].processId = rec.processId;
            items[i].envelopeProtoVersion = rec.envelopeProtoVersion;
            items[i].metadataSize = static_cast<uint32_t>(rec.metadata.size());

            char *typeDst = reinterpret_cast<char *>(cursor);
            if (!rec.hostType.empty())
            {
                std::memcpy(typeDst, rec.hostType.data(), rec.hostType.size());
            }
            typeDst[rec.hostType.size()] = '\0';
            items[i].hostType = typeDst;
            cursor += rec.hostType.size() + 1U;

            if (!rec.metadata.empty())
            {
                std::memcpy(cursor, rec.metadata.data(), rec.metadata.size());
                items[i].metadata = cursor;
                cursor += rec.metadata.size();
            }
            else
            {
                items[i].metadata = NULL;
            }
        }

        *outHosts = items;
        *outCount = static_cast<uint32_t>(records.size());
        return RUNTIME_SDK_TRUE;
    }

    // 先清空每个有效的输出参数。枚举可能分配内存并抛出，成功复制后才交出所有权。
    template <typename ReadHosts>
    inline runtime_sdk_bool_t listHostSnapshot(runtime_host_info_t **items, uint32_t *count, ReadHosts readHosts)
    {
        if (items)
            *items = nullptr;
        if (count)
            *count = 0;
        if (!items || !count)
            return RUNTIME_SDK_FALSE;
        return sdkCall([&] { return copyHostList(readHosts(), items, count); });
    }
} // namespace rapidlink
