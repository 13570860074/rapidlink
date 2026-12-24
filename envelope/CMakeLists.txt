cmake_minimum_required(VERSION 3.14)

project(RapidLinkEnvelope LANGUAGES CXX)

set(RAPIDLINK_ENVELOPE_VERSION "v1.0.0")

if(EMSCRIPTEN)
    set(ENVELOPE_PLATFORM "wasm")
elseif(WIN32)
    set(ENVELOPE_PLATFORM "win")
elseif(APPLE)
    set(ENVELOPE_PLATFORM "macos")
else()
    set(ENVELOPE_PLATFORM "linux")
endif()

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)
endif()

if(EMSCRIPTEN)
    set(ENVELOPE_ARCH "wasm32")
elseif(CMAKE_SIZEOF_VOID_P EQUAL 8)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
        set(ENVELOPE_ARCH "arm64")
    else()
        set(ENVELOPE_ARCH "x64")
    endif()
else()
    set(ENVELOPE_ARCH "x86")
endif()

if(APPLE AND CMAKE_OSX_ARCHITECTURES)
    if(CMAKE_OSX_ARCHITECTURES MATCHES ";")
        set(ENVELOPE_ARCH "universal")
    elseif(CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
        set(ENVELOPE_ARCH "arm64")
    else()
        set(ENVELOPE_ARCH "x64")
    endif()
endif()

option(ENVELOPE_BUILD_SHARED "Build the Envelope shared library" OFF)
option(ENVELOPE_BUILD_STATIC "Build the Envelope static library" ON)
set(RAPIDLINK_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>" CACHE STRING "MSVC runtime library for RapidLink libraries")

set(ENVELOPE_SOURCE
    src/envelope.cpp
)

function(envelope_configure_target target output_name)
    target_include_directories(${target}
        PUBLIC
            ${CMAKE_CURRENT_SOURCE_DIR}/include
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )

    set_target_properties(${target} PROPERTIES
        OUTPUT_NAME "${output_name}"
        PREFIX ""
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN YES
    )

    if(MSVC)
        set_property(TARGET ${target} PROPERTY MSVC_RUNTIME_LIBRARY "${RAPIDLINK_MSVC_RUNTIME_LIBRARY}")
        target_compile_options(${target} PRIVATE /utf-8 /W3)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -finput-charset=UTF-8)
    endif()
endfunction()

if(ENVELOPE_BUILD_SHARED)
    add_library(envelope SHARED ${ENVELOPE_SOURCE})
    add_library(RapidLink::Envelope ALIAS envelope)
    add_library(OpenCax::Envelope ALIAS envelope)
    envelope_configure_target(envelope "envelope_${ENVELOPE_PLATFORM}_${ENVELOPE_ARCH}_${RAPIDLINK_ENVELOPE_VERSION}")
    target_compile_definitions(envelope PUBLIC ENVELOPE_BUILD)
    target_compile_definitions(envelope PRIVATE ENVELOPE_IMPLEMENTATION)

    if(WIN32)
        set_target_properties(envelope PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS OFF)
    endif()

    install(TARGETS envelope
        RUNTIME DESTINATION bin
        LIBRARY DESTINATION lib
        ARCHIVE DESTINATION lib
    )
endif()

if(ENVELOPE_BUILD_STATIC)
    add_library(envelope_static STATIC ${ENVELOPE_SOURCE})
    add_library(RapidLink::EnvelopeStatic ALIAS envelope_static)
    add_library(OpenCax::EnvelopeStatic ALIAS envelope_static)
    envelope_configure_target(envelope_static "envelope_static_${ENVELOPE_PLATFORM}_${ENVELOPE_ARCH}_${RAPIDLINK_ENVELOPE_VERSION}")
    target_compile_definitions(envelope_static PUBLIC ENVELOPE_BUILD ENVELOPE_STATIC)
    set_target_properties(envelope_static PROPERTIES POSITION_INDEPENDENT_CODE ON)

    install(TARGETS envelope_static
        ARCHIVE DESTINATION lib
    )
endif()

if(ENVELOPE_BUILD_SHARED OR ENVELOPE_BUILD_STATIC)
    install(FILES
        include/envelope.h
        DESTINATION include
    )
endif()

include(CTest)
if(BUILD_TESTING AND (TARGET envelope_static OR TARGET envelope))
    if(TARGET envelope_static)
        set(ENVELOPE_TEST_LIBRARY RapidLink::EnvelopeStatic)
    else()
        set(ENVELOPE_TEST_LIBRARY RapidLink::Envelope)
    endif()
    add_executable(envelope_tests tests/envelope-test.cpp)
    target_link_libraries(envelope_tests PRIVATE ${ENVELOPE_TEST_LIBRARY})
    add_test(NAME envelope.roundtrip COMMAND envelope_tests)
endif()
