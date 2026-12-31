cmake_minimum_required(VERSION 3.21)

project(RapidLinkNodeNative LANGUAGES CXX)

set(RAPIDLINK_NODE_NATIVE_VERSION "v1.0.0")

set(RAPIDLINK_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>" CACHE STRING "MSVC runtime library for RapidLink libraries")
set(CMAKE_MSVC_RUNTIME_LIBRARY "${RAPIDLINK_MSVC_RUNTIME_LIBRARY}")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# -----------------------------------------------------------------------------
# 平台与架构
# -----------------------------------------------------------------------------

if(WIN32)
  set(NODE_NATIVE_PLATFORM "win")
elseif(APPLE)
  set(NODE_NATIVE_PLATFORM "macos")
else()
  set(NODE_NATIVE_PLATFORM "linux")
endif()

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  if(CMAKE_VS_PLATFORM_NAME STREQUAL "ARM64" OR
     (NOT CMAKE_VS_PLATFORM_NAME AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$"))
    set(NODE_NATIVE_ARCH "arm64")
  else()
    set(NODE_NATIVE_ARCH "x64")
  endif()
else()
  set(NODE_NATIVE_ARCH "x86")
endif()

if(APPLE AND CMAKE_OSX_ARCHITECTURES)
  list(LENGTH CMAKE_OSX_ARCHITECTURES NODE_NATIVE_OSX_ARCH_COUNT)
  if(NODE_NATIVE_OSX_ARCH_COUNT GREATER 1)
    message(FATAL_ERROR "node_native 不支持多架构（universal）产物：${CMAKE_OSX_ARCHITECTURES}，请按单一架构分别构建")
  endif()
  list(GET CMAKE_OSX_ARCHITECTURES 0 NODE_NATIVE_OSX_ARCH)
  string(TOLOWER "${NODE_NATIVE_OSX_ARCH}" NODE_NATIVE_OSX_ARCH)
  if(NODE_NATIVE_OSX_ARCH MATCHES "^(arm64|arm64e)$")
    set(NODE_NATIVE_ARCH "arm64")
  elseif(NODE_NATIVE_OSX_ARCH MATCHES "^(x86_64|x86_64h)$")
    set(NODE_NATIVE_ARCH "x64")
  else()
    message(FATAL_ERROR "node_native 不支持的 macOS 架构：${NODE_NATIVE_OSX_ARCH}")
  endif()
endif()

# -----------------------------------------------------------------------------
# 仓库内同级依赖路径（零外部仓库、零 rapidbuf / flatbuffers 依赖）
# -----------------------------------------------------------------------------

set(NODE_NATIVE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(NODE_NATIVE_SOURCE "${NODE_NATIVE_ROOT}/src")

get_filename_component(RAPIDLINK_ROOT "${NODE_NATIVE_ROOT}/.." ABSOLUTE)
set(RAPID_RUNTIME_ENVELOPE_DIR "${RAPIDLINK_ROOT}/envelope" CACHE PATH "Path to envelope directory")
set(RAPID_RUNTIME_3RDPARTY_DIR "${RAPIDLINK_ROOT}/3rdparty" CACHE PATH "Path to 3rdparty directory")
set(ENGINE_NATIVE_PREBUILDS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/typescript/prebuilds" CACHE PATH "Prebuilds directory for TypeScript client package")

if(NOT TARGET RapidLink::Common)
  add_subdirectory("${RAPIDLINK_ROOT}/common" "${CMAKE_CURRENT_BINARY_DIR}/common")
endif()

if(NOT TARGET RapidLink::EnvelopeStatic)
  add_subdirectory(
    "${RAPID_RUNTIME_ENVELOPE_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}/envelope"
  )
endif()

# -----------------------------------------------------------------------------
# Node 头文件
# -----------------------------------------------------------------------------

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
message(STATUS "NODE_RUNTIME_VERSION=${NODE_RUNTIME_VERSION}")
message(STATUS "NODE_HEADER_ROOT=${NODE_HEADER_ROOT}")
message(STATUS "NODE_UV_INCLUDE_DIR=${NODE_UV_INCLUDE_DIR}")

# -----------------------------------------------------------------------------
# node_native 原生扩展
# -----------------------------------------------------------------------------

set(NODE_NATIVE_SOURCES
  "${NODE_NATIVE_SOURCE}/node-binding/addon.cpp"
  "${NODE_NATIVE_SOURCE}/application/application.cpp"
  "${NODE_NATIVE_SOURCE}/node-binding/connection-binding.cpp"
  "${NODE_NATIVE_SOURCE}/node-binding/connection-callbacks.cpp"
  "${NODE_NATIVE_SOURCE}/node-binding/connection-send.cpp"
  "${NODE_NATIVE_SOURCE}/host-manager/host-manager.cpp"
  "${NODE_NATIVE_SOURCE}/system-manager/system-manager.cpp"
  "${NODE_NATIVE_SOURCE}/system-manager/thread-dispatch-service.cpp"
  "${NODE_NATIVE_SOURCE}/task-manager/task-manager.cpp"
  "${NODE_NATIVE_SOURCE}/connect-manager/connect-manager.cpp"
  "${NODE_NATIVE_SOURCE}/connect-manager/host-connect/host-connect-service.cpp"
  "${NODE_NATIVE_SOURCE}/connect-manager/host-fast-channel/host-fast-channel.cpp"
  "${NODE_NATIVE_SOURCE}/connect-manager/http-websocket/websocket-client.cpp"
  "${NODE_NATIVE_SOURCE}/connect-manager/shared-memory/shared-memory-client.cpp"
  "${NODE_NATIVE_SOURCE}/connect-manager/shared-memory/shared-memory-transport.cpp"
  "${NODE_NATIVE_SOURCE}/connect-manager/shared-memory/posix-shared-memory-client.cpp"
  "${NODE_NATIVE_SOURCE}/connect-manager/shared-memory/windows-shared-memory-client.cpp"
)

add_library(node_native MODULE ${NODE_NATIVE_SOURCES})
target_link_libraries(node_native PRIVATE RapidLink::EnvelopeStatic RapidLink::Common)

target_include_directories(node_native PRIVATE
  "${NODE_NATIVE_SOURCE}"
  "${NODE_NATIVE_SOURCE}/application"
  "${NODE_NATIVE_SOURCE}/node-binding"
  "${NODE_NATIVE_SOURCE}/host-manager"
  "${NODE_NATIVE_SOURCE}/event-manager"
  "${NODE_NATIVE_SOURCE}/system-manager"
  "${NODE_NATIVE_SOURCE}/connect-manager"
  "${RAPID_RUNTIME_ENVELOPE_DIR}/include"
)
target_include_directories(node_native SYSTEM PRIVATE
  "${NODE_HEADER_ROOT}/include/node"
  "${NODE_UV_INCLUDE_DIR}"
  "${RAPID_RUNTIME_3RDPARTY_DIR}"
  "${RAPID_RUNTIME_3RDPARTY_DIR}/utils"
  "${RAPID_RUNTIME_3RDPARTY_DIR}/nanotime"
  "${RAPID_RUNTIME_3RDPARTY_DIR}/websocketpp"
  "${RAPID_RUNTIME_3RDPARTY_DIR}/asio/asio/include"
)
target_compile_definitions(node_native PRIVATE
  NAPI_VERSION=8
  NOMINMAX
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
if(WIN32)
  # 与 Host 保持一致，避免 Asio 线程支持取决于 Windows 头文件的包含顺序。
  target_compile_definitions(node_native PRIVATE WIN32_LEAN_AND_MEAN ASIO_HAS_THREADS=1)
endif()

if(MSVC)
  target_compile_options(node_native PRIVATE /utf-8 /EHsc /W4 /wd4267)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(node_native PRIVATE -Wall -Wextra -finput-charset=UTF-8)
endif()

set_target_properties(node_native PROPERTIES
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN YES
  PREFIX ""
  SUFFIX ".node"
  OUTPUT_NAME "node_client_${NODE_NATIVE_PLATFORM}_${NODE_NATIVE_ARCH}_${RAPIDLINK_NODE_NATIVE_VERSION}"
)

add_custom_command(TARGET node_native POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E
    "$<IF:$<CONFIG:Debug>,true,make_directory>"
    "$<$<NOT:$<CONFIG:Debug>>:${ENGINE_NATIVE_PREBUILDS_DIR}>"
  COMMAND ${CMAKE_COMMAND} -E
    "$<IF:$<CONFIG:Debug>,true,copy_if_different>"
    "$<$<NOT:$<CONFIG:Debug>>:$<TARGET_FILE:node_native>>"
    "$<$<NOT:$<CONFIG:Debug>>:${ENGINE_NATIVE_PREBUILDS_DIR}/$<TARGET_FILE_NAME:node_native>>"
  COMMAND_EXPAND_LISTS
  VERBATIM
  COMMENT "Syncing non-Debug node_native artifact to ${ENGINE_NATIVE_PREBUILDS_DIR}"
)

if(WIN32)
  set(NODE_LIBRARY_ARCH "${NODE_NATIVE_ARCH}")
  if(NODE_NATIVE_ARCH STREQUAL "x86")
    set(NODE_LIBRARY_ARCH ia32)
  endif()
  if(NOT EXISTS "${NODE_HEADER_ROOT}/${NODE_LIBRARY_ARCH}/node.lib")
    message(FATAL_ERROR "Missing ${NODE_HEADER_ROOT}/${NODE_LIBRARY_ARCH}/node.lib. Set NODE_HEADER_ROOT to the matching node-gyp cache.")
  endif()
  if(MSVC)
    target_sources(node_native PRIVATE "${NODE_NATIVE_SOURCE}/node-binding/win-delay-load-hook.cpp")
    target_link_libraries(node_native PRIVATE delayimp)
    target_link_options(node_native PRIVATE "/DELAYLOAD:node.exe")
  endif()
  target_link_libraries(node_native PRIVATE "${NODE_HEADER_ROOT}/${NODE_LIBRARY_ARCH}/node.lib" ws2_32 mswsock bcrypt)
elseif(APPLE)
  target_link_options(node_native PRIVATE "-undefined" "dynamic_lookup")
  # Apple Silicon 默认由链接器签名，Intel 构建也生成本地签名以供 Rosetta 加载。
  if(NODE_NATIVE_ARCH STREQUAL "x64")
    include(CheckLinkerFlag)
    check_linker_flag(CXX "LINKER:-adhoc_codesign" NODE_NATIVE_HAS_ADHOC_CODESIGN)
    if(NODE_NATIVE_HAS_ADHOC_CODESIGN)
      target_link_options(node_native PRIVATE "LINKER:-adhoc_codesign")
    endif()
  endif()
  set_target_properties(node_native PROPERTIES BUILD_RPATH "@loader_path" INSTALL_RPATH "@loader_path")
  find_package(Threads REQUIRED)
  target_link_libraries(node_native PRIVATE Threads::Threads)
else()
  set_target_properties(node_native PROPERTIES BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
  find_package(Threads REQUIRED)
  target_link_libraries(node_native PRIVATE Threads::Threads dl)
  target_link_libraries(node_native PRIVATE rt)
endif()

list(LENGTH NODE_NATIVE_SOURCES NODE_NATIVE_SOURCE_COUNT)
message(STATUS "node_native source files: ${NODE_NATIVE_SOURCE_COUNT}")
message(STATUS "node_native prebuilds dir: ${ENGINE_NATIVE_PREBUILDS_DIR}")
