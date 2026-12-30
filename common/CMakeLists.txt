# Internal headers only. Each endpoint consumes the same definitions in its own binary.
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
