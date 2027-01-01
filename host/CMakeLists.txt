cmake_minimum_required(VERSION 3.21)

project(RapidLinkHost LANGUAGES C CXX)

set(RAPIDLINK_RUNTIME_VERSION "v1.0.0")

set(RAPIDLINK_RUNTIME_PLATFORM "win")
if(EMSCRIPTEN)
    set(RAPIDLINK_RUNTIME_PLATFORM "wasm")
elseif(WIN32)
    set(RAPIDLINK_RUNTIME_PLATFORM "win")
elseif(APPLE)
    set(RAPIDLINK_RUNTIME_PLATFORM "macos")
else()
    set(RAPIDLINK_RUNTIME_PLATFORM "linux")
endif()

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(RAPIDLINK_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>" CACHE STRING "MSVC runtime library for RapidLink libraries")
set(CMAKE_MSVC_RUNTIME_LIBRARY "${RAPIDLINK_MSVC_RUNTIME_LIBRARY}")

if(EMSCRIPTEN)
    set(RUNTIME_ARCH "wasm32")
elseif(CMAKE_SIZEOF_VOID_P EQUAL 8)
    if(CMAKE_VS_PLATFORM_NAME STREQUAL "ARM64" OR
       (NOT CMAKE_VS_PLATFORM_NAME AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$"))
        set(RUNTIME_ARCH "arm64")
    else()
        set(RUNTIME_ARCH "x64")
    endif()
else()
    set(RUNTIME_ARCH "x86")
endif()

if(APPLE AND CMAKE_OSX_ARCHITECTURES)
    if(CMAKE_OSX_ARCHITECTURES MATCHES ";")
        set(RUNTIME_ARCH "universal")
    elseif(CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
        set(RUNTIME_ARCH "arm64")
    else()
        set(RUNTIME_ARCH "x64")
    endif()
endif()

get_filename_component(RAPIDLINK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(RAPIDLINK_ENVELOPE_DIR "${RAPIDLINK_ROOT}/envelope" CACHE PATH "Path to envelope directory")
set(RAPIDLINK_3RDPARTY_DIR "${RAPIDLINK_ROOT}/3rdparty" CACHE PATH "Path to 3rdparty directory")
set(RAPIDLINK_HOST_BIN_DIR "" CACHE PATH "Optional external output directory for host artifacts")
set(ENGINE_RUNTIME_PREBUILDS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/typescript/prebuilds" CACHE PATH "Prebuilds directory for @rapidlink/host")

if(EMSCRIPTEN)
    set(_RUNTIME_DEFAULT_BUILD_SHARED OFF)
    set(_RUNTIME_DEFAULT_BUILD_STATIC ON)
else()
    set(_RUNTIME_DEFAULT_BUILD_SHARED ON)
    set(_RUNTIME_DEFAULT_BUILD_STATIC OFF)
endif()
option(RUNTIME_BUILD_SHARED "Build the RapidLink Host shared library" ${_RUNTIME_DEFAULT_BUILD_SHARED})
option(RUNTIME_BUILD_STATIC "Build the RapidLink Host static library" ${_RUNTIME_DEFAULT_BUILD_STATIC})
option(RUNTIME_BUILD_NODE "Build runtime_node N-API addon for @rapidlink/host" OFF)

set(RUNTIME_PRIVATE_INCLUDE_DIRS
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/application
    ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime-api
    ${CMAKE_CURRENT_SOURCE_DIR}/src/event-manager
    ${CMAKE_CURRENT_SOURCE_DIR}/src/host-manager
    ${CMAKE_CURRENT_SOURCE_DIR}/src/connect-manager
    ${CMAKE_CURRENT_SOURCE_DIR}/src/task-manager
    ${CMAKE_CURRENT_SOURCE_DIR}/src/system-manager
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${RAPIDLINK_ENVELOPE_DIR}/include
)
set(RUNTIME_SYSTEM_INCLUDE_DIRS
    ${RAPIDLINK_3RDPARTY_DIR}
    ${RAPIDLINK_3RDPARTY_DIR}/utils
)
if(NOT EMSCRIPTEN)
    list(APPEND RUNTIME_SYSTEM_INCLUDE_DIRS
        ${RAPIDLINK_3RDPARTY_DIR}/websocketpp
        ${RAPIDLINK_3RDPARTY_DIR}/nanotime
        ${RAPIDLINK_3RDPARTY_DIR}/asio/asio/include
    )
endif()

set(RUNTIME_PUBLIC_INCLUDE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/include)

set(RUNTIME_COMMON_DEFINITIONS
    RUNTIME_BUILD
    RUNTIME_SDK_BUILD
    NOMINMAX
)
if(WIN32)
    # windows.h 可能先于 Asio 引入，避免旧 WinSock 与 WinSock2 冲突。
    # MinGW 的 _MT 可能由系统头定义。统一启用线程，避免不同源文件生成不同的 Asio TLS 布局。
    list(APPEND RUNTIME_COMMON_DEFINITIONS WIN32_LEAN_AND_MEAN ASIO_HAS_THREADS=1)
endif()
if(NOT EMSCRIPTEN)
    list(APPEND RUNTIME_COMMON_DEFINITIONS
        ASIO_STANDALONE
        ASIO_DISABLE_VISIBILITY
        _WEBSOCKETPP_CPP11_THREAD_
        _WEBSOCKETPP_CPP11_FUNCTIONAL_
        _WEBSOCKETPP_CPP11_SYSTEM_ERROR_
        _WEBSOCKETPP_CPP11_RANDOM_DEVICE_
        _WEBSOCKETPP_CPP11_MEMORY_
        _WEBSOCKETPP_CPP11_CHRONO_
        _WEBSOCKETPP_CPP11_TYPE_TRAITS_
        _WEBSOCKETPP_CPP11_ALIGNED_STORAGE_
    )
endif()

set(RUNTIME_CORE_SOURCES
    src/application/application.cpp
    src/runtime-api/runtime-api.cpp
    src/task-manager/host-dispatch.cpp
    src/event-manager/event-manager.cpp
    src/system-manager/system-manager.cpp
    src/system-manager/thread-dispatch-service.cpp
    src/host-manager/host-manager.cpp
    src/script-manager/script-manager.cpp
    src/connect-manager/connect-manager.cpp
    src/connect-manager/host-connect/host-connect-service.cpp
    src/connect-manager/shared-memory/shared-memory-transport.cpp
)

if(EMSCRIPTEN)
    list(APPEND RUNTIME_CORE_SOURCES
        src/connect-manager/host-connect/wasm-host-connect-service.cpp
        src/connect-manager/shared-memory/wasm-shared-memory-server.cpp
    )
    set(RUNTIME_HOST_SOURCES ${RUNTIME_CORE_SOURCES})
else()
    list(APPEND RUNTIME_CORE_SOURCES
        src/system-manager/timehub-service.cpp
        src/connect-manager/host-connect/native-host-connect-service.cpp
        src/connect-manager/host-fast-channel/host-fast-channel.cpp
        src/connect-manager/shared-memory/windows-shared-memory-server.cpp
        src/connect-manager/shared-memory/posix-shared-memory-server.cpp
        src/connect-manager/http-websocket/http-wheel-server.cpp
        src/connect-manager/http-websocket/websocket-server.cpp
    )
    set(RUNTIME_HOST_SOURCES
        ${RUNTIME_CORE_SOURCES}
        src/system-manager/thread-dispatch/windows-thread-dispatch.cpp
        src/system-manager/thread-dispatch/mac-thread-dispatch.cpp
    )
endif()

include(CTest)

set(_RUNTIME_SAVED_BUILD_TESTING "${BUILD_TESTING}")
set(BUILD_TESTING OFF)
if(NOT TARGET RapidLink::Common)
    add_subdirectory("${RAPIDLINK_ROOT}/common" "${CMAKE_CURRENT_BINARY_DIR}/common")
endif()

if(NOT TARGET RapidLink::EnvelopeStatic)
    add_subdirectory(
        "${RAPIDLINK_ENVELOPE_DIR}"
        "${CMAKE_CURRENT_BINARY_DIR}/envelope"
    )
endif()
set(BUILD_TESTING "${_RUNTIME_SAVED_BUILD_TESTING}")

function(runtime_configure_common_options target)
    if(APPLE)
        target_link_libraries(${target} PRIVATE "-framework CoreFoundation")
    endif()
    target_compile_features(${target} PRIVATE cxx_std_11)
    target_include_directories(${target} SYSTEM PRIVATE ${RUNTIME_SYSTEM_INCLUDE_DIRS})
    set_target_properties(${target} PROPERTIES
        C_VISIBILITY_PRESET hidden
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN YES
    )
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8 /FS /W4 /wd4267)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -Wall -Wextra -finput-charset=UTF-8 -fexec-charset=UTF-8)
    endif()
endfunction()

if(RUNTIME_BUILD_SHARED)
    add_library(runtime SHARED ${RUNTIME_HOST_SOURCES})
    add_library(RapidLink::Host ALIAS runtime)
    target_include_directories(runtime
        PUBLIC ${RUNTIME_PUBLIC_INCLUDE_DIRS}
        PRIVATE ${RUNTIME_PRIVATE_INCLUDE_DIRS}
    )
    target_link_libraries(runtime PRIVATE RapidLink::EnvelopeStatic RapidLink::Tasks)
    target_compile_definitions(runtime PRIVATE ${RUNTIME_COMMON_DEFINITIONS})
    runtime_configure_common_options(runtime)

    if(WIN32 OR APPLE)
        add_executable(runtime-debug-host examples/debug-host/main.cpp)
        target_link_libraries(runtime-debug-host PRIVATE RapidLink::Host)
        if(MSVC)
            target_compile_options(runtime-debug-host PRIVATE /utf-8)
        endif()
        if(APPLE)
            target_link_libraries(runtime-debug-host PRIVATE "-framework CoreFoundation")
            set_target_properties(runtime-debug-host PROPERTIES INSTALL_RPATH "@executable_path/../lib")
        else()
            target_link_libraries(runtime-debug-host PRIVATE user32)
        endif()
        install(TARGETS runtime-debug-host RUNTIME DESTINATION bin)
    endif()

    set_target_properties(runtime PROPERTIES
        OUTPUT_NAME "runtime_${RAPIDLINK_RUNTIME_PLATFORM}_${RUNTIME_ARCH}_${RAPIDLINK_RUNTIME_VERSION}"
        PREFIX ""
    )

    if(NOT "${RAPIDLINK_HOST_BIN_DIR}" STREQUAL "")
        add_custom_command(TARGET runtime POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${RAPIDLINK_HOST_BIN_DIR}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:runtime>" "${RAPIDLINK_HOST_BIN_DIR}/$<TARGET_FILE_NAME:runtime>"
            COMMENT "Copying runtime artifact to ${RAPIDLINK_HOST_BIN_DIR}"
        )
    endif()

    if(WIN32)
        target_link_libraries(runtime PRIVATE ws2_32 mswsock user32 bcrypt advapi32)
    else()
        find_package(Threads REQUIRED)
        target_link_libraries(runtime PRIVATE Threads::Threads)
        if(UNIX AND NOT APPLE)
            target_link_libraries(runtime PRIVATE rt)
        endif()
    endif()
endif()

if(RUNTIME_BUILD_STATIC)
    add_library(runtime_static STATIC ${RUNTIME_HOST_SOURCES})
    add_library(RapidLink::HostStatic ALIAS runtime_static)
    target_include_directories(runtime_static
        PUBLIC ${RUNTIME_PUBLIC_INCLUDE_DIRS}
        PRIVATE ${RUNTIME_PRIVATE_INCLUDE_DIRS}
    )
    target_compile_definitions(runtime_static
        PUBLIC RUNTIME_SDK_STATIC
        PRIVATE ${RUNTIME_COMMON_DEFINITIONS}
    )
    target_link_libraries(runtime_static PRIVATE RapidLink::EnvelopeStatic RapidLink::Tasks)
    set_target_properties(runtime_static PROPERTIES
        OUTPUT_NAME "runtime_static_${RAPIDLINK_RUNTIME_PLATFORM}_${RUNTIME_ARCH}_${RAPIDLINK_RUNTIME_VERSION}"
        POSITION_INDEPENDENT_CODE ON
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN YES
    )
    runtime_configure_common_options(runtime_static)

    if(EMSCRIPTEN)
        # 单线程 WASM 无需链接 pthread 或 librt
    elseif(WIN32)
        target_link_libraries(runtime_static PUBLIC ws2_32 mswsock user32 bcrypt advapi32)
    else()
        find_package(Threads REQUIRED)
        target_link_libraries(runtime_static PUBLIC Threads::Threads)
        if(UNIX AND NOT APPLE)
            target_link_libraries(runtime_static PUBLIC rt)
        endif()
    endif()
endif()

# -------------------------- 可选 Node.js 原生扩展（runtime_node） --------------------------
if(RUNTIME_BUILD_NODE)
    if(NOT DEFINED NODE_HEADER_ROOT OR "${NODE_HEADER_ROOT}" STREQUAL "")
        if(NOT DEFINED NODE_RUNTIME_VERSION)
            execute_process(
                COMMAND node -p "process.version"
                OUTPUT_VARIABLE NODE_RUNTIME_VERSION
                OUTPUT_STRIP_TRAILING_WHITESPACE
                COMMAND_ERROR_IS_FATAL ANY
            )
            string(REGEX REPLACE "^v" "" NODE_RUNTIME_VERSION "${NODE_RUNTIME_VERSION}")
        endif()
        set(_NODE_HEADER_CANDIDATES "")
        if(CMAKE_HOST_WIN32)
            list(APPEND _NODE_HEADER_CANDIDATES "$ENV{LOCALAPPDATA}/node-gyp/Cache/${NODE_RUNTIME_VERSION}")
        elseif(CMAKE_HOST_APPLE)
            list(APPEND _NODE_HEADER_CANDIDATES
                "$ENV{HOME}/Library/Caches/node-gyp/${NODE_RUNTIME_VERSION}"
                "$ENV{HOME}/.cache/node-gyp/${NODE_RUNTIME_VERSION}"
            )
        else()
            list(APPEND _NODE_HEADER_CANDIDATES "$ENV{HOME}/.cache/node-gyp/${NODE_RUNTIME_VERSION}")
        endif()
        if(NOT CMAKE_HOST_WIN32)
            execute_process(
                COMMAND node -p "const fs=require('fs'),p=require('path');p.resolve(fs.realpathSync(process.execPath),'..','..')"
                OUTPUT_VARIABLE _NODE_INSTALL_PREFIX
                OUTPUT_STRIP_TRAILING_WHITESPACE
                RESULT_VARIABLE _NODE_PREFIX_RESULT
            )
            if(_NODE_PREFIX_RESULT EQUAL 0 AND NOT "${_NODE_INSTALL_PREFIX}" STREQUAL "")
                list(APPEND _NODE_HEADER_CANDIDATES "${_NODE_INSTALL_PREFIX}")
            endif()
        endif()
        foreach(_CANDIDATE IN LISTS _NODE_HEADER_CANDIDATES)
            if(EXISTS "${_CANDIDATE}/include/node/node_api.h")
                set(NODE_HEADER_ROOT "${_CANDIDATE}")
                break()
            endif()
        endforeach()
    endif()
    if(NOT EXISTS "${NODE_HEADER_ROOT}/include/node/node_api.h")
        message(FATAL_ERROR "Node-API headers missing; set NODE_HEADER_ROOT to a Node headers installation")
    endif()
    find_path(NODE_UV_INCLUDE_DIR uv.h
        PATHS
            "${NODE_HEADER_ROOT}/include/node"
            "${NODE_HEADER_ROOT}/include"
            "$ENV{HOMEBREW_PREFIX}/include"
            /opt/homebrew/include
            /usr/local/include
    )
    if(NOT NODE_UV_INCLUDE_DIR)
        message(FATAL_ERROR "libuv headers missing; set NODE_UV_INCLUDE_DIR to a directory containing uv.h")
    endif()

    set(RUNTIME_NODE_SOURCES
        src/node-binding/runtime-node-addon.cpp
        src/node-binding/node-callbacks.cpp
        ${RUNTIME_HOST_SOURCES}
    )

    add_library(runtime_node MODULE ${RUNTIME_NODE_SOURCES})
    target_link_libraries(runtime_node PRIVATE RapidLink::EnvelopeStatic RapidLink::Tasks)
    target_include_directories(runtime_node PRIVATE
        ${RUNTIME_PRIVATE_INCLUDE_DIRS}
    )
    target_include_directories(runtime_node SYSTEM PRIVATE
        "${NODE_HEADER_ROOT}/include/node"
        "${NODE_UV_INCLUDE_DIR}"
    )
    target_compile_definitions(runtime_node PRIVATE
        NAPI_VERSION=8
        RUNTIME_SDK_STATIC
        ${RUNTIME_COMMON_DEFINITIONS}
    )
    runtime_configure_common_options(runtime_node)
    set_target_properties(runtime_node PROPERTIES
        PREFIX ""
        SUFFIX ".node"
        OUTPUT_NAME "node_host_${RAPIDLINK_RUNTIME_PLATFORM}_${RUNTIME_ARCH}_${RAPIDLINK_RUNTIME_VERSION}"
    )
    add_custom_command(TARGET runtime_node POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E
            "$<IF:$<CONFIG:Debug>,true,make_directory>"
            "$<$<NOT:$<CONFIG:Debug>>:${ENGINE_RUNTIME_PREBUILDS_DIR}>"
        COMMAND ${CMAKE_COMMAND} -E
            "$<IF:$<CONFIG:Debug>,true,copy_if_different>"
            "$<$<NOT:$<CONFIG:Debug>>:$<TARGET_FILE:runtime_node>>"
            "$<$<NOT:$<CONFIG:Debug>>:${ENGINE_RUNTIME_PREBUILDS_DIR}/$<TARGET_FILE_NAME:runtime_node>>"
        COMMAND_EXPAND_LISTS
        VERBATIM
        COMMENT "Syncing non-Debug runtime_node artifact to ${ENGINE_RUNTIME_PREBUILDS_DIR}"
    )
    if(MSVC)
        target_compile_options(runtime_node PRIVATE /EHsc)
    endif()
    if(WIN32)
        set(NODE_LIBRARY_ARCH "${RUNTIME_ARCH}")
        if(RUNTIME_ARCH STREQUAL "x86")
            set(NODE_LIBRARY_ARCH ia32)
        endif()
        if(NOT EXISTS "${NODE_HEADER_ROOT}/${NODE_LIBRARY_ARCH}/node.lib")
            message(FATAL_ERROR "Missing ${NODE_HEADER_ROOT}/${NODE_LIBRARY_ARCH}/node.lib. Set NODE_HEADER_ROOT to the matching node-gyp cache.")
        endif()
        if(MSVC)
            target_sources(runtime_node PRIVATE src/node-binding/win-delay-load-hook.cpp)
            target_link_libraries(runtime_node PRIVATE delayimp)
            target_link_options(runtime_node PRIVATE "/DELAYLOAD:node.exe")
        endif()
        target_link_libraries(runtime_node PRIVATE "${NODE_HEADER_ROOT}/${NODE_LIBRARY_ARCH}/node.lib" ws2_32 mswsock user32 bcrypt advapi32)
    elseif(APPLE)
        find_package(Threads REQUIRED)
        target_link_options(runtime_node PRIVATE "-undefined" "dynamic_lookup")
        set_target_properties(runtime_node PROPERTIES BUILD_RPATH "@loader_path" INSTALL_RPATH "@loader_path")
        target_link_libraries(runtime_node PRIVATE Threads::Threads)
    else()
        find_package(Threads REQUIRED)
        set_target_properties(runtime_node PROPERTIES BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
        target_link_libraries(runtime_node PRIVATE Threads::Threads dl rt)
    endif()
endif()

# 保留 loader 头文件的相对目录结构。envelope.h 和依赖库由 Envelope 安装。
if(NOT EMSCRIPTEN AND (TARGET runtime OR TARGET runtime_static))
    if(TARGET runtime)
        install(TARGETS runtime RUNTIME DESTINATION bin LIBRARY DESTINATION lib ARCHIVE DESTINATION lib)
    endif()
    if(TARGET runtime_static)
        install(TARGETS runtime_static ARCHIVE DESTINATION lib)
    endif()
    install(FILES ${RAPIDLINK_ROOT}/common/protocol/runtime-types.h ${RAPIDLINK_ROOT}/common/protocol/runtime-adapter.hpp include/runtime-sdk.h include/runtime-sdk.hpp DESTINATION include)
    install(FILES loader/c/runtime-sdk-c.h DESTINATION loader/c)
    install(FILES loader/cpp/runtime-sdk-cpp.h DESTINATION loader/cpp)
    install(FILES ${RAPIDLINK_ROOT}/common/dispatch/RuntimeEndpoint.cs csharp/RuntimeSdk.cs DESTINATION csharp)
    install(FILES ${RAPIDLINK_ROOT}/common/dispatch/_rapidlink_runtime.py python/runtime_sdk.py DESTINATION python)
    install(FILES examples/debug-host/main.cpp DESTINATION examples/debug-host)
    include("${RAPIDLINK_ROOT}/common/install-readme.cmake")
    rapidlink_install_readme(README.md)
    install(FILES "${RAPIDLINK_ROOT}/LICENSE" "${RAPIDLINK_ROOT}/THIRD-PARTY-NOTICES.txt" DESTINATION .)
endif()

# -------------------------- 单元测试（CTest） --------------------------
if(BUILD_TESTING AND EMSCRIPTEN AND TARGET runtime_static)
    find_program(RAPIDLINK_NODE node REQUIRED)
    add_executable(runtime-wasm-test tests/wasm-host-test.cpp)
    target_link_libraries(runtime-wasm-test PRIVATE RapidLink::HostStatic)
    target_link_options(runtime-wasm-test PRIVATE -sMODULARIZE=1 -sENVIRONMENT=node)
    foreach(mode shared fallback)
        add_test(NAME rapidlink.wasm-${mode} COMMAND "${RAPIDLINK_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm-host-test.mjs" "$<TARGET_FILE:runtime-wasm-test>" "${mode}")
        set_tests_properties(rapidlink.wasm-${mode} PROPERTIES TIMEOUT 15)
    endforeach()
endif()

if(BUILD_TESTING AND NOT EMSCRIPTEN AND TARGET runtime)
    set(_RUNTIME_TEST_INCLUDE_DIRS
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/loader/c
        ${CMAKE_CURRENT_SOURCE_DIR}/loader/cpp
    )

    add_executable(runtime-sdk-test tests/runtime-sdk-test.cpp)
    set_target_properties(runtime-sdk-test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
    target_include_directories(runtime-sdk-test PRIVATE
        ${_RUNTIME_TEST_INCLUDE_DIRS}
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(runtime-sdk-test PRIVATE RapidLink::EnvelopeStatic RapidLink::Common ${CMAKE_DL_LIBS})
    if(MSVC)
        target_compile_options(runtime-sdk-test PRIVATE /utf-8 /Zc:preprocessor)
    elseif(NOT WIN32)
        find_package(Threads REQUIRED)
        target_link_libraries(runtime-sdk-test PRIVATE Threads::Threads)
    endif()

    add_library(runtime-sdk-c-headers OBJECT tests/sdk-headers.c)
    target_include_directories(runtime-sdk-c-headers PRIVATE ${_RUNTIME_TEST_INCLUDE_DIRS})
    if(MSVC)
        target_compile_options(runtime-sdk-c-headers PRIVATE /utf-8)
    endif()

    add_library(runtime-sdk-cxx03-headers OBJECT tests/sdk-headers.cpp)
    set_target_properties(runtime-sdk-cxx03-headers PROPERTIES
        CXX_STANDARD 98
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_include_directories(runtime-sdk-cxx03-headers PRIVATE ${_RUNTIME_TEST_INCLUDE_DIRS})
    if(MSVC)
        target_compile_options(runtime-sdk-cxx03-headers PRIVATE /utf-8)
    endif()

    foreach(stub IN ITEMS missing bad-abi bad-envelope)
        add_library(runtime-sdk-${stub} SHARED tests/runtime-sdk-stub.cpp)
        target_include_directories(runtime-sdk-${stub} PRIVATE ${RUNTIME_PUBLIC_INCLUDE_DIRS})
        target_compile_definitions(runtime-sdk-${stub} PRIVATE RUNTIME_SDK_BUILD)
        if(MSVC)
            target_compile_options(runtime-sdk-${stub} PRIVATE /utf-8)
        endif()
    endforeach()
    target_compile_definitions(runtime-sdk-missing PRIVATE RUNTIME_TEST_MISSING_EXPORTS)
    target_compile_definitions(runtime-sdk-bad-abi PRIVATE RUNTIME_TEST_BAD_ABI)
    target_compile_definitions(runtime-sdk-bad-envelope PRIVATE RUNTIME_TEST_BAD_ENVELOPE)

    add_test(NAME runtime.envelope COMMAND runtime-sdk-test)
    add_test(NAME runtime.native COMMAND runtime-sdk-test
        "$<TARGET_FILE:runtime>"
        "$<TARGET_FILE:runtime-sdk-missing>"
        "$<TARGET_FILE:runtime-sdk-bad-abi>"
        "$<TARGET_FILE:runtime-sdk-bad-envelope>")
    set_tests_properties(runtime.native PROPERTIES TIMEOUT 30)

    option(RUNTIME_BUILD_BINDING_TESTS "Enable Python/C# ABI v1 binding integration tests" ON)

    if(RUNTIME_BUILD_BINDING_TESTS)
        find_package(Python3 COMPONENTS Interpreter QUIET)
        if(Python3_Interpreter_FOUND)
            set(_RUNTIME_PYTHON "${Python3_EXECUTABLE}")
            # 相同指针宽度不能区分 Intel 与 Apple Silicon，使用目标架构启动通用解释器。
            if(APPLE AND CMAKE_OSX_ARCHITECTURES MATCHES "^(arm64|x86_64)$")
                list(PREPEND _RUNTIME_PYTHON /usr/bin/arch "-${CMAKE_OSX_ARCHITECTURES}")
            endif()
            if(WIN32)
                # Windows ARM64 上也能运行 x64 Python，需检查解释器自身的目标架构。
                execute_process(COMMAND ${_RUNTIME_PYTHON} -c
                    "import sysconfig; print({'win32':'x86','win-amd64':'x64','win-arm64':'arm64'}.get(sysconfig.get_platform(), 'unknown'))"
                    OUTPUT_VARIABLE _RUNTIME_PYTHON_ARCH OUTPUT_STRIP_TRAILING_WHITESPACE)
                set(_RUNTIME_PYTHON_EXPECTED "${RUNTIME_ARCH}")
            else()
                execute_process(COMMAND ${_RUNTIME_PYTHON} -c "import struct; print(struct.calcsize('P'))"
                    OUTPUT_VARIABLE _RUNTIME_PYTHON_ARCH OUTPUT_STRIP_TRAILING_WHITESPACE)
                set(_RUNTIME_PYTHON_EXPECTED "${CMAKE_SIZEOF_VOID_P}")
            endif()
        endif()
        if(Python3_Interpreter_FOUND AND _RUNTIME_PYTHON_ARCH STREQUAL _RUNTIME_PYTHON_EXPECTED)
            add_test(NAME runtime.python COMMAND ${_RUNTIME_PYTHON}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_runtime_sdk.py"
                "$<TARGET_FILE:runtime>")
            set_tests_properties(runtime.python PROPERTIES TIMEOUT 40)
            if(RAPIDLINK_BUILD_CLIENT AND NOT CMAKE_CROSSCOMPILING)
                add_test(NAME rapidlink.python-client COMMAND ${_RUNTIME_PYTHON} -B
                    "${RAPIDLINK_ROOT}/client/tests/test_client.py"
                    "$<TARGET_FILE:runtime>" "$<TARGET_FILE:rapidlink_client>"
                    "$<TARGET_FILE:runtime-sdk-missing>" "$<TARGET_FILE:runtime-sdk-bad-abi>"
                    "$<TARGET_FILE:runtime-sdk-bad-envelope>")
                set_tests_properties(rapidlink.python-client PROPERTIES TIMEOUT 20)
            endif()
            if(MINGW)
                get_filename_component(_RUNTIME_MINGW_BIN_DIR "${CMAKE_CXX_COMPILER}" DIRECTORY)
                set_tests_properties(runtime.python PROPERTIES
                    ENVIRONMENT "RAPIDLINK_TEST_DLL_DIR=${_RUNTIME_MINGW_BIN_DIR}")
                if(TEST rapidlink.python-client)
                    set_tests_properties(rapidlink.python-client PROPERTIES
                        ENVIRONMENT "RAPIDLINK_TEST_DLL_DIR=${_RUNTIME_MINGW_BIN_DIR}")
                endif()
            endif()
        else()
            message(STATUS "Skipping runtime.python: no matching ${RUNTIME_ARCH} Python interpreter")
        endif()
        if(Python3_Interpreter_FOUND AND TARGET runtime-debug-host)
            add_test(NAME runtime.platform COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_debug_host.py" "$<TARGET_FILE:runtime-debug-host>")
            set_tests_properties(runtime.platform PROPERTIES TIMEOUT 15)
        endif()

        if(WIN32)
            find_program(RAPIDLINK_CSC csc PATHS "C:/Windows/Microsoft.NET/Framework64/v4.0.30319")
            if(RAPIDLINK_CSC)
                set(_RUNTIME_CSHARP_PLATFORM "${RUNTIME_ARCH}")
                if(RUNTIME_ARCH STREQUAL "arm64")
                    # Framework 自带的旧 csc 不接受 /platform:arm64，由本机 CLR 选择架构。
                    set(_RUNTIME_CSHARP_PLATFORM anycpu)
                endif()
                set(_RUNTIME_CSHARP_TEST "${CMAKE_CURRENT_BINARY_DIR}/runtime-sdk-csharp-test.exe")
                get_filename_component(_RUNTIME_CSHARP_LOADER "${CMAKE_CURRENT_SOURCE_DIR}/csharp/RuntimeSdk.cs" ABSOLUTE)
                file(TO_NATIVE_PATH "${RAPIDLINK_ROOT}/common/dispatch/RuntimeEndpoint.cs" _RUNTIME_CSHARP_ENDPOINT_NATIVE)
                file(TO_NATIVE_PATH "${_RUNTIME_CSHARP_LOADER}" _RUNTIME_CSHARP_LOADER_NATIVE)
                file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/tests/runtime-sdk-csharp-test.cs" _RUNTIME_CSHARP_SOURCE_NATIVE)
                file(TO_NATIVE_PATH "${_RUNTIME_CSHARP_TEST}" _RUNTIME_CSHARP_TEST_NATIVE)
                add_custom_command(OUTPUT "${_RUNTIME_CSHARP_TEST}"
                    COMMAND "${RAPIDLINK_CSC}" /nologo /utf8output /platform:${_RUNTIME_CSHARP_PLATFORM}
                        "/out:${_RUNTIME_CSHARP_TEST_NATIVE}" "${_RUNTIME_CSHARP_ENDPOINT_NATIVE}" "${_RUNTIME_CSHARP_LOADER_NATIVE}" "${_RUNTIME_CSHARP_SOURCE_NATIVE}"
                    DEPENDS "${RAPIDLINK_ROOT}/common/dispatch/RuntimeEndpoint.cs" csharp/RuntimeSdk.cs tests/runtime-sdk-csharp-test.cs VERBATIM)
                add_custom_target(runtime-sdk-csharp ALL DEPENDS "${_RUNTIME_CSHARP_TEST}")
                add_test(NAME runtime.csharp COMMAND "${_RUNTIME_CSHARP_TEST}" "$<TARGET_FILE:runtime>")
                set_tests_properties(runtime.csharp PROPERTIES TIMEOUT 30)
            else()
                message(STATUS "Skipping runtime.csharp: set RAPIDLINK_CSC to csc.exe")
            endif()
        endif()
    endif()
endif()
