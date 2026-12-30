# RapidLink 内部共享头文件

`RapidLink::Common` 是 CMake `INTERFACE` 目标，供 Host 和原生 Client 在各自的二进制中编译使用。构建任一端时自动引入。公开 SDK 和 Envelope 的 C ABI 保持独立。

| 模块或文件 | 两端共用 | 各端负责 |
| --- | --- | --- |
| [shared-memory](shared-memory/native-layout.h) | Windows 和 POSIX 的槽位、等待标记、通知状态及命名后缀 | 宿主创建映射，客户端打开映射。两端各自完成原子操作、等待和唤醒。WASM 使用独立的多槽布局。 |
| [host-registry](host-registry/host-registry-reader.h) | 目录解析、记录编解码、锁位置、枚举、清理和排序 | [宿主写入端](../host/src/host-manager/host-registry-writer.h)创建目录、发布记录、持有存活锁和注销。 |
| [protocol](protocol/handshake.h) | 控制帧编号、握手能力、宿主信息、元数据编码和大小限制 | 两端各自负责握手流程、任务调度和连接状态。TypeScript 的浏览器实现独立编译。 |
| [wire-frame.h](protocol/wire-frame.h) | 原生共享内存的帧版本和长度验证，区分半包与不可恢复的帧头错误 | 浏览器和 WASM 客户端的大小限制在 [wire-limits.ts](../client/typescript/src/wire-limits.ts) 中维护。 |
| [sync-limits.h](sync-limits.h) | 原生端的同步嵌套上限为 64 层 | Host 和 Client 分别统计本地调用深度。TypeScript 端在 [TaskManager](../client/typescript/src/task/task.manager.ts) 中按 JS 线程计数。 |

## 兼容性验证

- [原生布局](shared-memory/native-layout.h)通过 `static_assert` 检查已发布的尺寸、对齐和偏移。单个槽可传输 1 MiB 数据，完整映射为 2,097,664 字节。完整信封最大为 64 MiB，超出槽容量时分片传输。
- [宿主测试](../host/tests/runtime-sdk-test.cpp)覆盖两端发现列表的 JSON 字段顺序、握手能力缺省值、二进制元数据和大小限制。注册记录要求有效的端口和进程 ID，握手对可选字段保留原有兼容规则。
- 修改通信格式后，运行[原生及 SDK 测试](../README.md#独立编译与测试)和[客户端集成测试](../client/README.md)，并交叉验证新旧两端能完成连接、同步调用和双向唤醒。
