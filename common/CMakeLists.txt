# Shared interfaces. Each endpoint consumes the same definitions in its own binary.
add_library(rapidlink_common INTERFACE)
add_library(RapidLink::Common ALIAS rapidlink_common)

target_compile_features(rapidlink_common INTERFACE cxx_std_11)

# Respect the dependency directory selected by either standalone build.
if(DEFINED RAPIDLINK_3RDPARTY_DIR)
    set(_common_deps "${RAPIDLINK_3RDPARTY_DIR}")
elseif(DEFINED RAPID_RUNTIME_3RDPARTY_DIR)
    set(_common_deps "${RAPID_RUNTIME_3RDPARTY_DIR}")
else()
    get_filename_component(_common_deps "${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty" ABSOLUTE)
endif()

target_include_directories(rapidlink_common INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}"
)
target_include_directories(rapidlink_common SYSTEM INTERFACE
    "${_common_deps}"
    "${_common_deps}/utils"
)

# Compile the scheduler in each binary with that endpoint's task-platform.h.
add_library(rapidlink_tasks INTERFACE)
add_library(RapidLink::Tasks ALIAS rapidlink_tasks)
target_link_libraries(rapidlink_tasks INTERFACE RapidLink::Common)
target_sources(rapidlink_tasks INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/task/task-manager.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/task/task-async.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/task/task-sync.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/task/task-stream-service.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/task/task-event-service.cpp"
)
