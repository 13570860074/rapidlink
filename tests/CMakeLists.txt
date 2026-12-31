# 直接链接双端传输实现，使用同一对真实的本机映射和通知对象，不依赖 Node.js。
set(host_transport ../host/src/connect-manager/shared-memory)
set(client_transport ../client/src/connect-manager/shared-memory)
add_executable(rapidlink-transport-test
    transport-test.cpp
    ${host_transport}/shared-memory-transport.cpp
    ${host_transport}/posix-shared-memory-server.cpp
    ${host_transport}/windows-shared-memory-server.cpp
    ${client_transport}/shared-memory-transport.cpp
    ${client_transport}/shared-memory-client.cpp
    ${client_transport}/posix-shared-memory-client.cpp
    ${client_transport}/windows-shared-memory-client.cpp
)
target_compile_features(rapidlink-transport-test PRIVATE cxx_std_17)
target_include_directories(rapidlink-transport-test PRIVATE ..)
target_include_directories(rapidlink-transport-test SYSTEM PRIVATE "${RAPIDLINK_3RDPARTY_DIR}/nanotime")
find_package(Threads REQUIRED)
target_link_libraries(rapidlink-transport-test PRIVATE RapidLink::Common RapidLink::EnvelopeStatic Threads::Threads)
if(WIN32)
    target_sources(rapidlink-transport-test PRIVATE ../host/src/system-manager/thread-dispatch/windows-thread-dispatch.cpp)
    target_compile_definitions(rapidlink-transport-test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(rapidlink-transport-test PRIVATE advapi32 user32)
    if(MSVC)
        target_compile_options(rapidlink-transport-test PRIVATE /utf-8)
        set_property(TARGET rapidlink-transport-test PROPERTY MSVC_RUNTIME_LIBRARY "${RAPIDLINK_MSVC_RUNTIME_LIBRARY}")
    endif()
elseif(APPLE)
    target_sources(rapidlink-transport-test PRIVATE ../host/src/system-manager/thread-dispatch/mac-thread-dispatch.cpp)
    target_link_libraries(rapidlink-transport-test PRIVATE "-framework CoreFoundation")
elseif(UNIX)
    target_link_libraries(rapidlink-transport-test PRIVATE rt)
endif()
add_test(NAME rapidlink.transport COMMAND rapidlink-transport-test)
set_tests_properties(rapidlink.transport PROPERTIES TIMEOUT 15)
