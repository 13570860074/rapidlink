cmake_minimum_required(VERSION 3.21)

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

if(EMSCRIPTEN)
    set(ENVELOPE_ARCH "wasm32")
elseif(CMAKE_SIZEOF_VOID_P EQUAL 8)
    if(CMAKE_VS_PLATFORM_NAME STREQUAL "ARM64" OR
       (NOT CMAKE_VS_PLATFORM_NAME AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$"))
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

set(RAPIDLINK_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>" CACHE STRING "MSVC runtime library for RapidLink libraries")
set(CMAKE_MSVC_RUNTIME_LIBRARY "${RAPIDLINK_MSVC_RUNTIME_LIBRARY}")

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
        target_compile_options(${target} PRIVATE /utf-8 /W3)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -finput-charset=UTF-8)
    endif()
endfunction()

add_library(envelope_static STATIC ${ENVELOPE_SOURCE})
add_library(RapidLink::EnvelopeStatic ALIAS envelope_static)
envelope_configure_target(envelope_static "envelope_static_${ENVELOPE_PLATFORM}_${ENVELOPE_ARCH}_${RAPIDLINK_ENVELOPE_VERSION}")
target_compile_definitions(envelope_static PUBLIC ENVELOPE_BUILD ENVELOPE_STATIC)
set_target_properties(envelope_static PROPERTIES POSITION_INDEPENDENT_CODE ON)

install(TARGETS envelope_static
    ARCHIVE DESTINATION lib
)
install(FILES
    include/envelope.h
    DESTINATION include
)

# 独立编解码器以源码交付。原生运行时只链接 EnvelopeStatic，不依赖这些语言环境。
install(FILES python/rapidlink_envelope/__init__.py python/rapidlink_envelope/py.typed
    DESTINATION python/rapidlink_envelope)
install(FILES csharp/Envelope.cs csharp/RapidLink.Envelope.csproj csharp/README.md csharp/README.zh-CN.md DESTINATION csharp)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/README.zh-CN.md")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/README.md" _envelope_doc_en)
string(REPLACE "(./README.zh-CN.md)" "(./README-envelope.zh-CN.md)" _envelope_doc_en "${_envelope_doc_en}")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/sdk/README-envelope.md" CONTENT "${_envelope_doc_en}" @ONLY)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/README.zh-CN.md" _envelope_doc_zh)
string(REPLACE "(./README.md)" "(./README-envelope.md)" _envelope_doc_zh "${_envelope_doc_zh}")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/sdk/README-envelope.zh-CN.md" CONTENT "${_envelope_doc_zh}" @ONLY)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/sdk/README-envelope.md"
    "${CMAKE_CURRENT_BINARY_DIR}/sdk/README-envelope.zh-CN.md"
    DESTINATION .)
install(FILES typescript/LICENSE DESTINATION .)
install(FILES typescript/README.md typescript/README.zh-CN.md DESTINATION typescript)
install(FILES tests/fixtures/v1.txt DESTINATION tests/fixtures)

include(CTest)
if(BUILD_TESTING)
    add_executable(envelope_tests tests/envelope-test.cpp)
    add_executable(envelope_vectors tests/envelope-vectors.cpp)
    foreach(target envelope_tests envelope_vectors)
        target_link_libraries(${target} PRIVATE RapidLink::EnvelopeStatic)
        if(MSVC)
            target_compile_options(${target} PRIVATE /utf-8)
        endif()
    endforeach()
    set(_vectors "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/v1.txt")
    add_test(NAME envelope.roundtrip COMMAND envelope_tests)
    add_test(NAME envelope.vectors COMMAND envelope_vectors "${_vectors}")

    if(NOT CMAKE_CROSSCOMPILING)
        find_package(Python3 3.8 COMPONENTS Interpreter QUIET)
        if(Python3_Interpreter_FOUND)
            add_test(NAME envelope.python COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_envelope.py")
            set_tests_properties(envelope.python PROPERTIES
                ENVIRONMENT "PYTHONPATH=${CMAKE_CURRENT_SOURCE_DIR}/python")
        endif()

        find_program(RAPIDLINK_DOTNET dotnet)
        if(RAPIDLINK_DOTNET)
            execute_process(COMMAND "${RAPIDLINK_DOTNET}" --list-sdks OUTPUT_VARIABLE _envelope_sdks)
            if(_envelope_sdks MATCHES "(^|\n)8\\.")
                set(_artifacts "${CMAKE_CURRENT_BINARY_DIR}/managed")
                add_test(NAME envelope.csharp-build COMMAND "${RAPIDLINK_DOTNET}" build
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/EnvelopeTests.csproj"
                    --artifacts-path "${_artifacts}" -c Release -p:NuGetAudit=false)
                set_tests_properties(envelope.csharp-build PROPERTIES FIXTURES_SETUP envelope_managed TIMEOUT 60)
                add_test(NAME envelope.csharp COMMAND "${RAPIDLINK_DOTNET}"
                    "${_artifacts}/bin/EnvelopeTests/release/EnvelopeTests.dll" "${_vectors}")
                set_tests_properties(envelope.csharp PROPERTIES FIXTURES_REQUIRED envelope_managed TIMEOUT 20)
            endif()
        endif()
    endif()
endif()
