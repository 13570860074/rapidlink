cmake_minimum_required(VERSION 3.21)

project(RapidLink VERSION 1.0.0 LANGUAGES C CXX)

option(RAPIDLINK_BUILD_HOST "Build RapidLink Host libraries and tests" ON)
option(RAPIDLINK_BUILD_HOST_NODE "Build RapidLink Host Node-API addon (runtime_node)" OFF)
option(RAPIDLINK_BUILD_CLIENT "Build independent Client C ABI" ON)
option(RAPIDLINK_BUILD_CLIENT_NODE "Build RapidLink Client Node-API addon (node_native)" OFF)

include(CTest)

add_subdirectory(envelope)

if(RAPIDLINK_BUILD_HOST OR ((RAPIDLINK_BUILD_CLIENT OR RAPIDLINK_BUILD_CLIENT_NODE) AND NOT EMSCRIPTEN))
    add_subdirectory(common)
endif()

if(RAPIDLINK_BUILD_HOST)
    set(RUNTIME_BUILD_NODE ${RAPIDLINK_BUILD_HOST_NODE} CACHE BOOL "Build runtime_node N-API addon" FORCE)
    add_subdirectory(host)
endif()

if((RAPIDLINK_BUILD_CLIENT OR RAPIDLINK_BUILD_CLIENT_NODE) AND NOT EMSCRIPTEN)
    add_subdirectory(client)
endif()

if(BUILD_TESTING AND RAPIDLINK_BUILD_HOST AND NOT EMSCRIPTEN)
    add_subdirectory(tests)
endif()
