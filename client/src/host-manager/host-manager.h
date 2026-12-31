#ifndef RAPIDLINK_CLIENT_HOST_MANAGER_H
#define RAPIDLINK_CLIENT_HOST_MANAGER_H

#include <string>

/** 本机宿主发现。 */
class HostManager
{
  public:
    /** 从本地文件锁宿主表只读获取在线宿主 JSON 字符串 */
    std::string runHostAppsString() const;

    /** 运行时尚未初始化时，返回统一的空宿主列表。 */
    static std::string emptyHostsJson();
};

#endif
