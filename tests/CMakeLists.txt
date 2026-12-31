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

if(TARGET rapidlink_client AND TARGET runtime)
    # 独立工程只检查 Client。组合工程额外检查 C99 和 C++98 同时包含双端头文件。
    target_compile_definitions(rapidlink-client-headers PRIVATE RAPIDLINK_TEST_BOTH_HEADERS)
    add_executable(rapidlink-native-client-test ../client/tests/native-test.cpp)
    target_compile_features(rapidlink-native-client-test PRIVATE cxx_std_17)
    target_link_libraries(rapidlink-native-client-test PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
    if(MSVC)
        target_compile_options(rapidlink-native-client-test PRIVATE /utf-8)
    endif()
    add_test(NAME rapidlink.native-client COMMAND rapidlink-native-client-test
        "$<TARGET_FILE:runtime>" "$<TARGET_FILE:rapidlink_client>")
    set_tests_properties(rapidlink.native-client PROPERTIES TIMEOUT 20)
endif()

if(TARGET rapidlink_client AND TARGET runtime AND RUNTIME_BUILD_BINDING_TESTS AND NOT CMAKE_CROSSCOMPILING)
    find_program(RAPIDLINK_DOTNET dotnet)
    if(RAPIDLINK_DOTNET)
        execute_process(COMMAND "${RAPIDLINK_DOTNET}" --list-sdks OUTPUT_VARIABLE _sdks)
        # 跨架构构建时，排除位数或指令集不同的 .NET 进程。
        execute_process(COMMAND "${RAPIDLINK_DOTNET}" --info OUTPUT_VARIABLE _dotnet_info)
        get_target_property(_client_name rapidlink_client OUTPUT_NAME)
        string(REGEX REPLACE "^client_[^_]+_([^_]+)_.*" "\\1" _client_arch "${_client_name}")
        if(_dotnet_info MATCHES "-${_client_arch}([ \r\n]|$)" AND _sdks MATCHES "(^|\n)8\\.")
            set(_artifacts "${CMAKE_CURRENT_BINARY_DIR}/managed")
            add_test(NAME rapidlink.csharp-build COMMAND "${RAPIDLINK_DOTNET}" build
                "${CMAKE_CURRENT_SOURCE_DIR}/../client/tests/ClientBinding.csproj"
                --artifacts-path "${_artifacts}" -c Release -p:NuGetAudit=false)
            set_tests_properties(rapidlink.csharp-build PROPERTIES FIXTURES_SETUP client_managed TIMEOUT 60)
            add_test(NAME rapidlink.csharp-client COMMAND "${RAPIDLINK_DOTNET}"
                "${_artifacts}/bin/ClientBinding/release/ClientBinding.dll"
                "$<TARGET_FILE:runtime>" "$<TARGET_FILE:rapidlink_client>"
                "$<TARGET_FILE:runtime-sdk-missing>" "$<TARGET_FILE:runtime-sdk-bad-abi>"
                "$<TARGET_FILE:runtime-sdk-bad-envelope>")
            set_tests_properties(rapidlink.csharp-client PROPERTIES FIXTURES_REQUIRED client_managed TIMEOUT 20)
        endif()
    endif()
endif()
