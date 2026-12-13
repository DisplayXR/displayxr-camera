# Copyright 2026, The DisplayXR Project and its contributors
# SPDX-License-Identifier: Apache-2.0
#
# Native build of DXR Camera (Android). The shared C++ lives in the repo's
# src/, the shaders in shaders/, the pinned vendored code in third_party/; this
# file names every source individually (no globs: a missing file must fail here).

cmake_minimum_required(VERSION 3.22.1)
project(displayxr_camera C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)

# ── Shaders -> SPIR-V headers (<name>.<stage>.h, array <name>_<stage>_data) ──
find_program(GLSLANG glslangValidator)
if(NOT GLSLANG)
    message(FATAL_ERROR "glslangValidator is required (the Vulkan SDK or `brew install glslang`)")
endif()
set(SHADER_HEADERS "")
foreach(S fullscreen.vert preview.frag rectify.frag capture.frag hud.vert hud.frag luma.frag)
    string(REPLACE "." "_" VN "${S}")
    set(HDR "${CMAKE_CURRENT_BINARY_DIR}/${S}.h")
    add_custom_command(
        OUTPUT ${HDR}
        COMMAND ${GLSLANG} -V --target-env vulkan1.1 ${REPO_ROOT}/shaders/${S} --vn ${VN}_data -o ${HDR}
        DEPENDS ${REPO_ROOT}/shaders/${S} ${REPO_ROOT}/shaders/rectify_map.glsl
        COMMENT "SPIR-V: ${S}")
    list(APPEND SHADER_HEADERS ${HDR})
endforeach()

# ── NativeActivity glue (NDK) ──
add_library(native_app_glue STATIC ${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c)
target_include_directories(native_app_glue PUBLIC ${ANDROID_NDK}/sources/android/native_app_glue)

# ── The runtime's convergence rule, verbatim (third_party/dxr_autoconv/VENDOR.md) ──
add_library(dxr_autoconv STATIC
    ${REPO_ROOT}/third_party/dxr_autoconv/util/u_stereo_auto.c
    ${REPO_ROOT}/third_party/dxr_autoconv/util/u_lift_autoconv.c)
target_include_directories(dxr_autoconv PUBLIC ${REPO_ROOT}/third_party/dxr_autoconv)
target_link_libraries(dxr_autoconv PUBLIC m)

# ── The camera UI module (src/ui, its README is the integration contract) ──
add_subdirectory(${REPO_ROOT}/src/ui ${CMAKE_CURRENT_BINARY_DIR}/camui)

# ── The file format (DisplayXR/displayxr-media, docs/FORMAT.md there): every capture is written with it ──
include(${REPO_ROOT}/cmake/dxrmedia.cmake)

find_package(OpenXR REQUIRED CONFIG)

add_library(displayxr_camera SHARED
    main.cpp
    ${REPO_ROOT}/src/camera_controller.cpp
    ${REPO_ROOT}/src/camera_modes.cpp
    ${REPO_ROOT}/src/camera_stream.cpp
    ${REPO_ROOT}/src/capture_geometry.cpp
    ${REPO_ROOT}/src/capture_meta.cpp
    ${REPO_ROOT}/src/file_util.cpp
    ${REPO_ROOT}/src/pixel_aspect.cpp
    ${REPO_ROOT}/src/capture_pass.cpp
    ${REPO_ROOT}/src/capture_sweep.cpp
    ${REPO_ROOT}/src/capture_list.cpp
    ${REPO_ROOT}/src/clip_player.cpp
    ${REPO_ROOT}/src/review_host.cpp
    ${REPO_ROOT}/src/review_media.cpp
    ${REPO_ROOT}/src/review_model.cpp
    ${REPO_ROOT}/src/review_source.cpp
    ${REPO_ROOT}/src/ahb_import.cpp
    ${REPO_ROOT}/src/camui_overlay.cpp
    ${REPO_ROOT}/src/camui_state.cpp
    ${REPO_ROOT}/src/convergence.cpp
    ${REPO_ROOT}/src/near_probe.cpp
    ${REPO_ROOT}/src/debug_hud.cpp
    ${REPO_ROOT}/src/depth_math.cpp
    ${REPO_ROOT}/src/focus_controller.cpp
    ${REPO_ROOT}/src/frame_layout.cpp
    ${REPO_ROOT}/src/gpu_frames.cpp
    ${REPO_ROOT}/src/host_intents.cpp
    ${REPO_ROOT}/src/jpeg_encode.cpp
    ${REPO_ROOT}/src/nv12_pair_source.cpp
    ${REPO_ROOT}/src/preview_renderer.cpp
    ${REPO_ROOT}/src/raw_pair_source.cpp
    ${REPO_ROOT}/src/gpu_pair_source.cpp
    ${REPO_ROOT}/src/recording.cpp
    ${REPO_ROOT}/src/refinement.cpp
    ${REPO_ROOT}/src/stereo_rectify.cpp
    ${REPO_ROOT}/src/still_capture.cpp
    ${REPO_ROOT}/src/still_logic.cpp
    ${REPO_ROOT}/src/capture_settings.cpp
    ${REPO_ROOT}/src/thumbnail.cpp
    ${REPO_ROOT}/src/ui_inputs.cpp
    ${REPO_ROOT}/src/video_recorder.cpp
    ${REPO_ROOT}/src/view_math.cpp
    ${REPO_ROOT}/src/screen_layout.cpp
    ${REPO_ROOT}/src/shutter_blink.cpp
    ${REPO_ROOT}/src/vk_util.cpp
    ${SHADER_HEADERS})

# The pinned extension headers FIRST, so they (and their openxr.h, 1.1.63) win
# over the loader AAR's copy.
target_include_directories(displayxr_camera BEFORE PRIVATE ${REPO_ROOT}/third_party/displayxr-openxr)
target_include_directories(displayxr_camera PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}
    ${REPO_ROOT}/src
    ${REPO_ROOT}/shaders
    ${REPO_ROOT}/third_party/stb)

set_target_properties(displayxr_camera PROPERTIES LINK_FLAGS "-u ANativeActivity_onCreate")
target_compile_options(displayxr_camera PRIVATE -Wall -Wno-unused-function)

# The frame path's CPU loops (the convergence luma remap and grids, the
# sharpness metric, the rule itself) run optimised in every build type: a
# Debug build at -O0 measured the luma remap at ~35 ms per probe instead of a
# few, which is not what the app costs.
set_source_files_properties(
    ${REPO_ROOT}/src/stereo_rectify.cpp
    ${REPO_ROOT}/src/convergence.cpp
    ${REPO_ROOT}/src/near_probe.cpp
    ${REPO_ROOT}/src/depth_math.cpp
    ${REPO_ROOT}/src/thumbnail.cpp
    ${REPO_ROOT}/src/jpeg_encode.cpp
    ${REPO_ROOT}/src/review_media.cpp
    ${REPO_ROOT}/src/clip_player.cpp
    PROPERTIES COMPILE_OPTIONS "-O2")
target_compile_options(dxr_autoconv PRIVATE -O2)

# Debug readout over the UI: ./gradlew :android:assembleDebug -PdxrcamDebugHud=1
option(DXRCAM_DEBUG_HUD "Draw the debug readout over the UI" OFF)
# The debug triggers (capture / review / dump files): debug builds only (android/build.gradle).
option(DXRCAM_DEBUG_TRIGGERS "Compile the unattended-check trigger files in" OFF)
if(DXRCAM_DEBUG_TRIGGERS)
    target_compile_definitions(displayxr_camera PRIVATE DXRCAM_DEBUG_TRIGGERS=1)
endif()
if(DXRCAM_DEBUG_HUD)
    target_compile_definitions(displayxr_camera PRIVATE DXRCAM_DEBUG_HUD=1)
endif()

target_link_libraries(displayxr_camera
    camui_vk
    camui
    dxrmedia
    native_app_glue
    dxr_autoconv
    OpenXR::openxr_loader
    vulkan
    mediandk
    nativewindow
    aaudio
    android
    log)
