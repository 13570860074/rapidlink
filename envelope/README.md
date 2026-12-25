# RapidLink Envelope

Runtime Envelope 的独立 CMake 子项目。模块只负责 32 字节对齐 Envelope 头（头部长度通过 `envelope_header_size(version)` 查询）和不透明 payload 的编解码，不依赖 Rapidbuf 或具体业务协议。

## CMake

作为子项目使用：

```cmake
set(ENVELOPE_BUILD_SHARED OFF)
set(ENVELOPE_BUILD_STATIC ON)
add_subdirectory(envelope)
target_link_libraries(app PRIVATE RapidLink::EnvelopeStatic)
```

默认构建静态库 `RapidLink::EnvelopeStatic`。需要单独动态库时可打开
`ENVELOPE_BUILD_SHARED`，对应 target 为 `RapidLink::Envelope`。

`host` 与 `client` 模块直接包含本目录的 `include/envelope.h`，既可随顶层 `CMakeLists.txt` 一起编译，也可单独构建：

```bash
cmake -S envelope -B build/envelope -DBUILD_TESTING=ON
cmake --build build/envelope --parallel
ctest --test-dir build/envelope --output-on-failure
```
