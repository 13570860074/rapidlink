/** node-native N-API 模块入口：初始化核心连接引擎并导出 connection 命名空间 */
#define NAPI_VERSION 8
#include <node_api.h>

#include "node-binding/connection-binding.h"

namespace
{
    /** N-API 模块加载钩子 */
    napi_value init(napi_env env, napi_value exports)
    {
        registerConnectionApi(env, exports);
        return exports;
    }
} // namespace

NAPI_MODULE(node_native, init)
