# SPDX-License-Identifier: Apache-2.0
#
# dxrmedia — reference writer/reader for docs/FORMAT.md (DisplayXR stereo media v1).
# Core: C++17, no platform or Android dependencies. Host: cmake -S libs/dxrmedia -B build-host
cmake_minimum_required(VERSION 3.16)
project(dxrmedia VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_directory_property(_dxrmedia_has_parent PARENT_DIRECTORY)
if(_dxrmedia_has_parent)
    set(_dxrmedia_top OFF)
else()
    set(_dxrmedia_top ON)
endif()

option(DXRMEDIA_BUILD_TESTS "Build the dxrmedia host tests" ${_dxrmedia_top})
option(DXRMEDIA_BUILD_TOOLS "Build dxrmedia-info" ${_dxrmedia_top})
option(DXRMEDIA_SANITIZE "Build with AddressSanitizer + UBSan (host)" OFF)

if(DXRMEDIA_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
    add_link_options(-fsanitize=address,undefined)
endif()

add_library(dxrmedia STATIC
    src/exif.cpp
    src/faststart.cpp
    src/fileio.cpp
    src/json.cpp
    src/stills.cpp
    src/tiff.cpp
    src/video.cpp
    src/xmp.cpp)
target_include_directories(dxrmedia PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(dxrmedia PRIVATE -Wall -Wextra -Wshadow)
endif()

if(DXRMEDIA_BUILD_TOOLS)
    add_executable(dxrmedia-info tools/dxrmedia_info.cpp)
    target_link_libraries(dxrmedia-info PRIVATE dxrmedia)
    add_executable(dxrmedia-faststart tools/dxrmedia_faststart.cpp)
    target_link_libraries(dxrmedia-faststart PRIVATE dxrmedia)
endif()

if(DXRMEDIA_BUILD_TESTS)
    enable_testing()
    set(DXRMEDIA_STB_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/stb)
    set(DXRMEDIA_TEST_OUT ${CMAKE_CURRENT_BINARY_DIR}/test-out)
    file(MAKE_DIRECTORY ${DXRMEDIA_TEST_OUT})
    foreach(t xmp_test stills_test strip_test video_test fuzz_test faststart_test)
        add_executable(${t} tests/${t}.cpp tests/test_util.cpp)
        target_link_libraries(${t} PRIVATE dxrmedia)
        target_include_directories(${t} PRIVATE ${DXRMEDIA_STB_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/src)
        target_compile_definitions(${t} PRIVATE DXRMEDIA_TEST_OUT="${DXRMEDIA_TEST_OUT}"
            DXRMEDIA_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        add_test(NAME ${t} COMMAND ${t})
    endforeach()
    set_tests_properties(fuzz_test PROPERTIES TIMEOUT 120)
    # Real clips for the fast-start copy (read only; optional): -DDXRMEDIA_FASTSTART_CLIPS=<dir of *_sbs.mp4>
    set(DXRMEDIA_FASTSTART_CLIPS "" CACHE PATH "directory of real *_sbs.mp4 clips for faststart_test (optional)")
    set_tests_properties(faststart_test PROPERTIES ENVIRONMENT "DXRMEDIA_FASTSTART_CLIPS=${DXRMEDIA_FASTSTART_CLIPS}"
        TIMEOUT 300)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        # stb_image_write uses sprintf and shifts negative ints (UB); not our code, test-only.
        set(_stb_opts -Wno-deprecated-declarations)
        if(DXRMEDIA_SANITIZE)
            list(APPEND _stb_opts -fno-sanitize=undefined)
        endif()
        set_source_files_properties(tests/test_util.cpp PROPERTIES COMPILE_OPTIONS "${_stb_opts}")
    endif()
    # Independent readers (exiftool, ffprobe, Python PIL) on the files the tests wrote.
    # Each check skips when its tool is missing; the script fails only on a real mismatch.
    if(DXRMEDIA_BUILD_TOOLS)
        add_test(NAME third_party_readers
            COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/third_party_readers.sh
                    ${DXRMEDIA_TEST_OUT} $<TARGET_FILE:dxrmedia-info>)
        set_tests_properties(third_party_readers PROPERTIES
            DEPENDS "stills_test;video_test" SKIP_RETURN_CODE 77)
        # ffmpeg / ffprobe on fast-start copies: same packets (stream hashes) in and out.
        add_test(NAME faststart_ffmpeg
            COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/faststart_ffmpeg.sh
                    ${DXRMEDIA_TEST_OUT} $<TARGET_FILE:dxrmedia-faststart> "${DXRMEDIA_FASTSTART_CLIPS}")
        set_tests_properties(faststart_ffmpeg PROPERTIES DEPENDS "video_test;faststart_test" SKIP_RETURN_CODE 77
            TIMEOUT 300)
    endif()
endif()
