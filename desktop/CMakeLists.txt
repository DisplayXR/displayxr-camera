# Copyright 2026, The DisplayXR Project and its contributors
# SPDX-License-Identifier: Apache-2.0
#
# DXR Camera for the desktop (Windows, macOS; Linux is guarded, not built yet).
#   cmake -S desktop -B build-desktop -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build build-desktop && ctest --test-dir build-desktop
# Needs: the Vulkan SDK (with glslangValidator), a C++17 compiler, git. SDL3 is
# taken from the system when it has one, else built; the OpenXR loader likewise.
cmake_minimum_required(VERSION 3.24)
project(dxr_camera_desktop LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()
# The C++ runtime is linked in: the app folder runs on a PC without the
# Visual C++ redistributable. Only C interfaces cross a DLL boundary here.
if(MSVC)
    set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

option(DXRCAM_RECORDER "record videos; needs scripts/build-recorder-ffmpeg.sh to have run" ON)
option(DXRCAM_STUB_RECORDER "for checks only: the video controls with a recorder that writes no file" OFF)
option(DXRCAM_DEBUG_TRIGGERS "--commands=<file>: unattended checks (app.cpp poll_commands)" OFF)

if(APPLE)
    set(PLATFORM macos)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 17)
elseif(WIN32)
    set(PLATFORM win)
else()
    set(PLATFORM linux)
endif()
set(APP dxr_camera_handle_vk_${PLATFORM})

# The version shown in the photos' metadata: the tag, or the tag + commits after it.
set(DXRCAM_VERSION "" CACHE STRING "version (empty: from git describe)")
set(VERSION_TEXT "${DXRCAM_VERSION}")
if(NOT VERSION_TEXT)
    find_package(Git QUIET)
    if(GIT_FOUND)
        execute_process(COMMAND ${GIT_EXECUTABLE} describe --tags --match "v[0-9]*" --always
            WORKING_DIRECTORY ${REPO_ROOT} OUTPUT_VARIABLE VERSION_TEXT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        string(REGEX REPLACE "^v" "" VERSION_TEXT "${VERSION_TEXT}")
    endif()
    if(NOT VERSION_TEXT)
        set(VERSION_TEXT "0.0.0")
    endif()
endif()

# ── Dependencies ──
include(FetchContent)
find_package(Threads REQUIRED)
find_package(Vulkan REQUIRED)

# The loader as a library beside the app: the app finds the machine's active runtime with it.
find_package(OpenXR CONFIG QUIET)
if(NOT OpenXR_FOUND)
    set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(BUILD_API_LAYERS OFF CACHE BOOL "" FORCE)
    set(DYNAMIC_LOADER ON CACHE BOOL "" FORCE)
    if(APPLE)
        # The vendored jsoncpp does not compile against current SDKs; Homebrew's has no
        # per-configuration location, which the map accepts.
        set(BUILD_WITH_SYSTEM_JSONCPP ON CACHE BOOL "" FORCE)
        foreach(C RELEASE RELWITHDEBINFO DEBUG)
            set(CMAKE_MAP_IMPORTED_CONFIG_${C} ";RELEASE;NOCONFIG")
        endforeach()
    endif()
    FetchContent_Declare(OpenXR
        GIT_REPOSITORY https://github.com/KhronosGroup/OpenXR-SDK.git
        GIT_TAG release-1.1.51
        GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(OpenXR)
    if(NOT TARGET OpenXR::openxr_loader)
        add_library(OpenXR::openxr_loader ALIAS openxr_loader)
    endif()
endif()

set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_SHARED ON CACHE BOOL "" FORCE)
set(SDL_STATIC OFF CACHE BOOL "" FORCE)
FetchContent_Declare(SDL3
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG release-3.2.10
    GIT_SHALLOW TRUE
    FIND_PACKAGE_ARGS NAMES SDL3)
FetchContent_MakeAvailable(SDL3)

set(CAMUI_VULKAN ON CACHE BOOL "" FORCE)
set(CAMUI_PREVIEW OFF CACHE BOOL "" FORCE)
set(CAMUI_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(${REPO_ROOT}/src/ui ${CMAKE_BINARY_DIR}/camui)
include(${REPO_ROOT}/cmake/dxrmedia.cmake)

add_library(dxr_autoconv STATIC
    ${REPO_ROOT}/third_party/dxr_autoconv/util/u_stereo_auto.c
    ${REPO_ROOT}/third_party/dxr_autoconv/util/u_lift_autoconv.c)
target_include_directories(dxr_autoconv PUBLIC ${REPO_ROOT}/third_party/dxr_autoconv)
if(NOT MSVC)
    target_link_libraries(dxr_autoconv PUBLIC m)
endif()

# ── Shaders -> SPIR-V headers, as in the Android build ──
find_program(GLSLANG glslangValidator HINTS "$ENV{VULKAN_SDK}/bin" "$ENV{VULKAN_SDK}/Bin")
if(NOT GLSLANG)
    message(FATAL_ERROR "glslangValidator is required (the Vulkan SDK or `brew install glslang`)")
endif()
set(SHADER_HEADERS "")
foreach(S fullscreen.vert preview.frag rectify.frag capture.frag hud.vert hud.frag luma.frag)
    string(REPLACE "." "_" VN "${S}")
    set(HDR "${CMAKE_CURRENT_BINARY_DIR}/shaders/${S}.h")
    add_custom_command(
        OUTPUT ${HDR}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/shaders
        COMMAND ${GLSLANG} -V --target-env vulkan1.1 ${REPO_ROOT}/shaders/${S} --vn ${VN}_data -o ${HDR}
        DEPENDS ${REPO_ROOT}/shaders/${S} ${REPO_ROOT}/shaders/rectify_map.glsl
        COMMENT "SPIR-V: ${S}")
    list(APPEND SHADER_HEADERS ${HDR})
endforeach()

# ── The phone app's shared code, the part that has no Android in it ──
set(S ${REPO_ROOT}/src)
add_library(dxrcam_shared STATIC ${SHADER_HEADERS}
    ${S}/camera_controller.cpp ${S}/camera_modes.cpp ${S}/camui_overlay.cpp ${S}/camui_state.cpp
    ${S}/capture_geometry.cpp ${S}/capture_meta.cpp ${S}/capture_pass.cpp ${S}/capture_settings.cpp
    ${S}/convergence.cpp ${S}/depth_math.cpp ${S}/file_util.cpp ${S}/focus_controller.cpp
    ${S}/frame_layout.cpp ${S}/gpu_frames.cpp ${S}/host_intents.cpp ${S}/jpeg_encode.cpp
    ${S}/near_probe.cpp ${S}/nv12_pair_source.cpp ${S}/pixel_aspect.cpp ${S}/preview_renderer.cpp
    ${S}/refinement.cpp ${S}/screen_layout.cpp ${S}/shutter_blink.cpp ${S}/stereo_rectify.cpp
    ${S}/still_capture.cpp ${S}/still_logic.cpp ${S}/thumbnail.cpp ${S}/ui_inputs.cpp
    ${S}/view_math.cpp ${S}/vk_util.cpp)
# The vendored XR_DXR_* headers come before the loader's own openxr/ directory.
target_include_directories(dxrcam_shared BEFORE PUBLIC ${REPO_ROOT}/third_party/displayxr-openxr)
target_include_directories(dxrcam_shared PUBLIC ${S} ${REPO_ROOT}/shaders ${CMAKE_CURRENT_BINARY_DIR}/shaders
    ${REPO_ROOT}/third_party/stb)
target_link_libraries(dxrcam_shared PUBLIC dxr_autoconv camui camui_vk dxrmedia OpenXR::openxr_loader
    Vulkan::Vulkan Threads::Threads)

# ── The desktop's own code ──
add_library(dxrcam_desktop STATIC
    camera_fake.cpp camera_select.cpp clip_frame.cpp clip_session.cpp desktop_camera.cpp desktop_settings.cpp
    microphone.cpp sbs_frame.cpp)
target_include_directories(dxrcam_desktop PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
include(${REPO_ROOT}/src/desktop/recorder/nv12_rows.cmake)
target_link_libraries(dxrcam_desktop PUBLIC dxrcam_shared dxrcam_nv12)

if(DXRCAM_STUB_RECORDER)
    set(RECORDER tests/clip_recorder_stub.cpp)
elseif(DXRCAM_RECORDER AND (APPLE OR WIN32))
    # No FFmpeg is an error, not a quiet app without video. -DDXRCAM_RECORDER=OFF for that.
    set(RECORDER clip_recorder_ffmpeg.cpp)
    add_subdirectory(${REPO_ROOT}/src/desktop/recorder ${CMAKE_BINARY_DIR}/recorder)
else()
    set(RECORDER clip_recorder_none.cpp)
endif()
add_executable(${APP} main.cpp app.cpp xr_app.cpp camera_usb.cpp
    microphone_$<IF:$<BOOL:${WIN32}>,wasapi,sdl>.cpp ${RECORDER}
    microphone_permission.$<IF:$<BOOL:${APPLE}>,mm,cpp>)
target_link_libraries(${APP} PRIVATE dxrcam_desktop SDL3::SDL3)
if(TARGET dxrcam_recorder)
    target_link_libraries(${APP} PRIVATE dxrcam_recorder)
    dxrcam_recorder_deploy(${APP})
endif()
target_compile_definitions(${APP} PRIVATE DXRCAM_VERSION="${VERSION_TEXT}")
if(DXRCAM_DEBUG_TRIGGERS)
    target_compile_definitions(${APP} PRIVATE DXRCAM_DEBUG_TRIGGERS=1)
endif()
foreach(T dxrcam_shared dxrcam_desktop ${APP})
    if(MSVC)
        target_compile_options(${T} PRIVATE /W3 /utf-8)
    else()
        target_compile_options(${T} PRIVATE -Wall -Wno-unused-function)
    endif()
endforeach()
if(MSVC)
    # fopen and the like: the code checks what they return.
    target_compile_definitions(dxr_autoconv PUBLIC _CRT_SECURE_NO_WARNINGS _USE_MATH_DEFINES NOMINMAX)
endif()

if(WIN32)
    set_target_properties(${APP} PROPERTIES WIN32_EXECUTABLE TRUE)
    target_sources(${APP} PRIVATE windows/resource.rc windows/utf8.manifest)
    target_link_libraries(${APP} PRIVATE ole32 avrt)
    if(MSVC)
        # vulkan-1.dll comes with the graphics driver. Loaded at first use, so that
        # --camera-list, --help and the error messages work on a PC without one.
        target_link_options(${APP} PRIVATE /DELAYLOAD:vulkan-1.dll)
        target_link_libraries(${APP} PRIVATE delayimp)
    endif()
    foreach(L SDL3::SDL3 OpenXR::openxr_loader)
        add_custom_command(TARGET ${APP} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:${L}> $<TARGET_FILE_DIR:${APP}>)
    endforeach()
elseif(APPLE)
    # A bare executable: the camera permission's sentence travels inside it.
    target_link_libraries(${APP} PRIVATE "-framework AVFoundation" "-framework Foundation")
    target_link_options(${APP} PRIVATE
        "LINKER:-sectcreate,__TEXT,__info_plist,${CMAKE_CURRENT_SOURCE_DIR}/macos/Info.plist")
endif()

# The workspace manifest beside the app (docs: displayxr-app-rules INV-9.1).
add_custom_command(TARGET ${APP} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:${APP}>/displayxr
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_CURRENT_SOURCE_DIR}/displayxr/dxr_camera_handle_vk.displayxr.json
        $<TARGET_FILE_DIR:${APP}>/displayxr/${APP}.displayxr.json
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_CURRENT_SOURCE_DIR}/displayxr/icon.png $<TARGET_FILE_DIR:${APP}>/displayxr/icon.png)

# ── Tests ──
enable_testing()
foreach(T test_camera_select test_sbs_frame test_desktop_camera test_desktop_settings
          test_clip_frame test_clip_session test_microphone test_mode_keys)
    add_executable(${T} tests/${T}.cpp)
    target_link_libraries(${T} PRIVATE dxrcam_desktop)
    add_test(NAME ${T} COMMAND ${T})
endforeach()
# The shared code's own tests, here for the desktop compilers.
foreach(T test_convergence test_view_math test_screen_layout test_ui_inputs test_camui_state test_host_intents
          test_still_logic test_shutter_blink test_capture_meta test_pixel_aspect test_file_util)
    add_executable(${T} ${REPO_ROOT}/tests/${T}.cpp)
    target_link_libraries(${T} PRIVATE dxrcam_shared)
    add_test(NAME ${T} COMMAND ${T})
endforeach()
