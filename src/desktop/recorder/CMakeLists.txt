# Copyright 2026, The DisplayXR Project and its contributors
# SPDX-License-Identifier: Apache-2.0
#
# The desktop clip recorder (recorder.h): a static library over two shared FFmpeg
# libraries (LGPL). Part of the desktop app's build, or on its own:
#   scripts/build-recorder-ffmpeg.sh
#   cmake -S src/desktop/recorder -B build-recorder -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build build-recorder && ctest --test-dir build-recorder --output-on-failure
cmake_minimum_required(VERSION 3.20)
project(dxrcam_recorder LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()
if(MSVC AND NOT CMAKE_MSVC_RUNTIME_LIBRARY)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
if(NOT APPLE AND NOT WIN32)
    message(FATAL_ERROR "The recorder has no encoders for this platform yet (macOS and Windows)")
endif()
get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)

if(PROJECT_IS_TOP_LEVEL)
    set(_top ON)
else()
    set(_top OFF)
endif()
option(DXRCAM_RECORDER_TESTS "Build the recorder's tests and dxr_record_test" ${_top})
set(DXRCAM_FFMPEG_ROOT "${REPO_ROOT}/build-recorder-ffmpeg/install" CACHE PATH
    "FFmpeg as scripts/build-recorder-ffmpeg.sh makes it")
if(NOT EXISTS "${DXRCAM_FFMPEG_ROOT}/include/libavcodec/avcodec.h")
    message(FATAL_ERROR "No FFmpeg at ${DXRCAM_FFMPEG_ROOT}: run scripts/build-recorder-ffmpeg.sh")
endif()

include(${REPO_ROOT}/cmake/dxrmedia.cmake)
include(nv12_rows.cmake)
find_package(Threads REQUIRED)

# The libraries that travel with every program that records.
if(WIN32)
    file(GLOB DXRCAM_RECORDER_RUNTIME "${DXRCAM_FFMPEG_ROOT}/bin/avcodec-*.dll" "${DXRCAM_FFMPEG_ROOT}/bin/avutil-*.dll")
    set(_avcodec "${DXRCAM_FFMPEG_ROOT}/lib/avcodec.lib")
    set(_avutil "${DXRCAM_FFMPEG_ROOT}/lib/avutil.lib")
else()
    # The names the programs ask for at run time: libavcodec.62.dylib, not the links to it.
    file(GLOB DXRCAM_RECORDER_RUNTIME "${DXRCAM_FFMPEG_ROOT}/lib/libavcodec.??.dylib"
        "${DXRCAM_FFMPEG_ROOT}/lib/libavutil.??.dylib")
    set(_avcodec "${DXRCAM_FFMPEG_ROOT}/lib/libavcodec.dylib")
    set(_avutil "${DXRCAM_FFMPEG_ROOT}/lib/libavutil.dylib")
endif()
list(LENGTH DXRCAM_RECORDER_RUNTIME _n)
if(NOT _n EQUAL 2)
    message(FATAL_ERROR "Expected two FFmpeg libraries in ${DXRCAM_FFMPEG_ROOT}, found: ${DXRCAM_RECORDER_RUNTIME}")
endif()

add_library(dxrcam_recorder STATIC
    audio_align.cpp color_convert.cpp complete.cpp encoder.cpp mp4_file.cpp nal.cpp prepare.cpp
    rec_file.cpp recorder.cpp
    ${REPO_ROOT}/src/recording.cpp)
target_include_directories(dxrcam_recorder
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
    PRIVATE ${REPO_ROOT}/src ${DXRCAM_FFMPEG_ROOT}/include)
target_link_libraries(dxrcam_recorder PUBLIC dxrmedia dxrcam_nv12 Threads::Threads PRIVATE ${_avcodec} ${_avutil})
if(WIN32)
    target_link_libraries(dxrcam_recorder PRIVATE ole32)
endif()
if(MSVC)
    target_compile_options(dxrcam_recorder PRIVATE /W3 /utf-8)
    target_compile_definitions(dxrcam_recorder PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
else()
    target_compile_options(dxrcam_recorder PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
    # The resampler runs on every sample of the clip, also in a debug build.
    set_source_files_properties(audio_align.cpp PROPERTIES COMPILE_OPTIONS "-O3")
endif()

# dxrcam_recorder_deploy(<target>...): the FFmpeg libraries beside the programs, their
# licences in licenses/. One copy step for all that share a folder: several at the
# same time get in each other's way.
function(dxrcam_recorder_deploy)
    list(GET ARGV 0 T)
    add_custom_target(${T}_ffmpeg
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${DXRCAM_RECORDER_RUNTIME} $<TARGET_FILE_DIR:${T}>
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${DXRCAM_FFMPEG_ROOT}/licenses $<TARGET_FILE_DIR:${T}>/licenses
        COMMENT "FFmpeg libraries and licences beside ${T}")
    foreach(P ${ARGV})
        add_dependencies(${P} ${T}_ffmpeg)
        if(APPLE)
            # Beside what the build adds (Homebrew's libraries of the desktop app), and first.
            target_link_options(${P} PRIVATE "LINKER:-rpath,@executable_path")
        endif()
    endforeach()
endfunction()
set(DXRCAM_RECORDER_RUNTIME "${DXRCAM_RECORDER_RUNTIME}" CACHE INTERNAL "")

if(DXRCAM_RECORDER_TESTS)
    enable_testing()
    add_executable(dxr_record_test tools/dxr_record_test.cpp)
    set(_programs dxr_record_test)
    foreach(T test_recorder_parts test_recorder)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/${T}.cpp")
            add_executable(${T} tests/${T}.cpp)
            list(APPEND _programs ${T})
            add_test(NAME ${T} COMMAND ${T} WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
            set_tests_properties(${T} PROPERTIES TIMEOUT 600)
        endif()
    endforeach()
    foreach(T ${_programs})
        target_link_libraries(${T} PRIVATE dxrcam_recorder)
        target_include_directories(${T} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tools ${REPO_ROOT}/tests)
        if(MSVC)
            target_compile_options(${T} PRIVATE /W3 /utf-8)
            target_compile_definitions(${T} PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
        else()
            target_compile_options(${T} PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
        endif()
    endforeach()
    dxrcam_recorder_deploy(${_programs})
endif()
