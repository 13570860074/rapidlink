[English](./README.md) | 简体中文

# RapidLink 双端公共实现

`RapidLink::Common` 是 CMake `INTERFACE` 目标，供 Host 和原生 Client 在各自的二进制中编译使用。构建任一端时自动引入。公开 SDK 和 Envelope 的 C ABI 保持独立。

| 模块或文件 | 两端共用 | 各端负责 |
| --- | --- | --- |
| [task](task/task-manager.h) | 任务 ID、调用链、同步栈、异步结果、流、事件和取消 | 两端分别提供 `task-platform.h` 和等待循环。Host 分配偶数 ID，Client 分配奇数 ID。 |
| [dispatch](dispatch/listeners.h) | 原生回调快照、异常回包、外部唤醒、Python 和 C# 绑定公共部分 | Host 可接入平台主循环。原生 Client 通过 `poll` 驱动，Node 插件通过 libuv 驱动。 |
| [shared-memory](shared-memory/native-layout.h) | Windows 和 POSIX 的槽位、等待标记、通知状态及命名后缀 | 宿主创建映射，客户端打开映射。两端各自完成原子操作、等待和唤醒。WASM 使用独立的多槽布局。 |
| [host-registry](host-registry/host-registry-reader.h) | 目录解析、记录编解码、锁位置、枚举、清理和排序 | [宿主写入端](../host/src/host-manager/host-registry-writer.h)创建目录、发布记录、持有存活锁和注销。 |
| [protocol](protocol/handshake.h) | 控制帧编号、握手能力、宿主信息、元数据编码和大小限制 | 两端各自负责握手流程和连接状态。TypeScript 的浏览器实现独立编译。 |
| [wire-frame.h](protocol/wire-frame.h) | 原生共享内存的帧版本和长度验证，区分半包与不可恢复的帧头错误 | 浏览器和 WASM 客户端的大小限制在 [wire-limits.ts](../client/typescript/src/wire-limits.ts) 中维护。 |
| [sync-limits.h](sync-limits.h) | 原生端的同步嵌套上限为 64 层 | Host 和 Client 分别统计本地调用深度。TypeScript 端在 [TaskManager](../client/typescript/src/task/task.manager.ts) 中按 JS 线程计数。 |

`RapidLink::Tasks` 是提供 C++ 源文件的 CMake 接口目标。Host 与独立 Client 动态库分别编译这些文件，互相不加载对方的库。Node Client 沿用原始帧接口与 TypeScript 调度器，以支持一个 JS 线程混合原生、浏览器及 WASM 通道。其原生等待与双端 C ABI 共用 [FTaskCallStack](task/task-call-stack.h) 的回复匹配和取消逻辑。

## 兼容性验证

- [原生布局](shared-memory/native-layout.h)通过 `static_assert` 检查尺寸、对齐和偏移。完整映射为 2,097,664 字节。[单槽容量和单帧上限](protocol/wire-limits.h)分别为 1 MiB 和 64 MiB，均包含 Envelope v1 的 48 字节包头。单帧载荷超过 1,048,528 字节时需要分片，最多可传输 67,108,816 字节载荷。
- [宿主测试](../host/tests/runtime-sdk-test.cpp)覆盖两端发现列表的 JSON 字段顺序、握手能力缺省值、二进制元数据和大小限制。注册记录要求有效的端口和进程 ID，握手对可选字段保留原有兼容规则。
- 修改通信格式后，运行[原生及 SDK 测试](../README.zh-CN.md#独立编译与测试)和[客户端集成测试](../client/README.zh-CN.md)，验证 Host 和 Client 能完成连接、同步调用和双向唤醒。
