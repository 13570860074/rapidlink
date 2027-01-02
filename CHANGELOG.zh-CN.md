[English](./CHANGELOG.md) | 简体中文

# RapidLink 更新记录

各包独立版本化。以下版本均使用 Envelope v1 的 48 字节包头，Host 和 Client 的 C ABI 均为 v1。

## 2027-01-02 · npm（UTC）

### @rapidlink/host 1.0.2 和 @rapidlink/client 1.0.2

- Host 与公共 C++ 核心：`FEvent` 新增 16 槽小事件 ID 直达数组；`ListenerRegistry` 改为派发期延迟释放，消除热路径 `shared_ptr` 原子引用计数开销；`FTaskManager` 新增 8 槽内联入站回复表与单客户端内联缓存；`envelope_decode` 消除重复清零。
- Client C++ 与 TypeScript：针对小载荷（`<= 4,080 B`）新增 4 整数参数 `sendInlineSyncFast`；针对大载荷新增散聚直写与仅载荷回写的 `sendRequestSyncFast`（`sendPayloadSync`），配合非原子主线程 `AliveFlag`/`AliveRef` 存活守卫、单连接直达缓存、`acquireSyncFast`/`releaseSyncFast` 及保持 V8 纯数据属性隐藏类的 32 位词因果链 ID（同时完整保留对旧版原生扩展的回退兼容）。

## 2027-01-01 · npm（UTC）

### @rapidlink/host 1.0.1 和 @rapidlink/client 1.0.1

- Windows 下，Host 和 Client 使用 acquire 语义读取共享内存序号和等待标志，写入时保留全内存屏障。原生 ABI 和 Envelope 线格式均保持 v1。
- 更新 Windows x64、x86 和 ARM64 原生扩展，两个 npm 包均包含英文和简体中文 README。

## 2026-12-31 · npm（UTC）

### @rapidlink/envelope 1.2.0

- 相比 1.1.0，`encodeEnvelope` 在缓冲区恰好容纳整帧时直接返回传入的 `Uint8Array`，省去额外的视图对象。缓冲区更大时只返回有效区间，容量不足时才分配新的帧缓冲区。
- 安装测试隔离上层目录的环境类型，覆盖 NodeNext 和 Bundler 两种模块解析方式。

### @rapidlink/host 1.0.0 和 @rapidlink/client 1.0.0

- 两个 npm 包均内置七个原生扩展，覆盖 Windows x64、x86、ARM64 以及 macOS 和 Linux 的 x64、ARM64。
- Client 依赖 `@rapidlink/envelope@^1.2.0`。
- Host 与 Client 共用 C++ 通信核心。订阅同一事件时复用底层订阅，通过 `subscribe` 和 `unsubscribe` 管理业务回调。
- 修复 WASM Host 内联 JavaScript 的严格比较运算符，保留元数据回调依赖的 UTF-8 转换函数。Worker 生成器会检查自定义导出名。
- 两个 npm 包均在根目录提供许可证和第三方声明，并附带未压缩的 JavaScript 与源映射。

## 未发布

### RapidLink.Envelope 1.0.0 （NuGet）

- 提供 .NET Standard 2.0、.NET Standard 2.1 和 .NET 8 程序集。仅 .NET Standard 2.0 依赖 `System.Memory`，供 .NET Framework 4.8 等消费方使用。
- 包含 XML 文档、可空引用标注以及独立的调试符号包。

### rapidlink-envelope 1.0.0 （PyPI）

- 提供带有 `py.typed` 的 Python 包，保留 `import rapidlink_envelope` 导入方式。源码部署时请复制整个 `rapidlink_envelope/` 目录。
