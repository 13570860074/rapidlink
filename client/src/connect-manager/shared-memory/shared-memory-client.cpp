#include "shared-memory-client.h"

#ifdef _WIN32
#include "windows-shared-memory-client.h"
#else
#include "posix-shared-memory-client.h"
#endif

/** 按编译平台创建对应的共享内存客户端实例 */
std::unique_ptr<SharedMemoryClient> createSharedMemoryClient()
{
#ifdef _WIN32
    return std::unique_ptr<SharedMemoryClient>(new WindowsSharedMemoryClient());
#else
    return std::unique_ptr<SharedMemoryClient>(new PosixSharedMemoryClient());
#endif
}
