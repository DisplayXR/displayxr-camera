# Copyright 2026, The DisplayXR Project and its contributors
# SPDX-License-Identifier: Apache-2.0
#
# Host tests for the viewfinder's pure code: the convergence wrapper around the
# vendored rule (third_party/dxr_autoconv) and the view geometry.
#   cmake -S tests -B build-host-tests && cmake --build build-host-tests && ctest --test-dir build-host-tests
cmake_minimum_required(VERSION 3.16)
project(dxrcam_host_tests C CXX)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

add_library(dxr_autoconv STATIC
    ${REPO_ROOT}/third_party/dxr_autoconv/util/u_stereo_auto.c
    ${REPO_ROOT}/third_party/dxr_autoconv/util/u_lift_autoconv.c)
target_include_directories(dxr_autoconv PUBLIC ${REPO_ROOT}/third_party/dxr_autoconv)
if(NOT MSVC)
    target_link_libraries(dxr_autoconv PUBLIC m)
endif()

add_library(dxrcam_core STATIC
    ${REPO_ROOT}/src/convergence.cpp
    ${REPO_ROOT}/src/near_probe.cpp
    ${REPO_ROOT}/src/camera_controller.cpp
    ${REPO_ROOT}/src/camui_state.cpp
    ${REPO_ROOT}/src/frame_layout.cpp
    ${REPO_ROOT}/src/host_intents.cpp
    ${REPO_ROOT}/src/ui_inputs.cpp
    ${REPO_ROOT}/src/view_math.cpp
    ${REPO_ROOT}/src/screen_layout.cpp
    ${REPO_ROOT}/src/stereo_rectify.cpp
    ${REPO_ROOT}/src/camera_modes.cpp
    ${REPO_ROOT}/src/depth_math.cpp
    ${REPO_ROOT}/src/focus_controller.cpp
    ${REPO_ROOT}/src/refinement.cpp
    ${REPO_ROOT}/src/capture_geometry.cpp
    ${REPO_ROOT}/src/capture_meta.cpp
    ${REPO_ROOT}/src/file_util.cpp
    ${REPO_ROOT}/src/pixel_aspect.cpp
    ${REPO_ROOT}/src/recording.cpp
    ${REPO_ROOT}/src/thumbnail.cpp
    ${REPO_ROOT}/src/jpeg_encode.cpp
    ${REPO_ROOT}/src/still_logic.cpp
    ${REPO_ROOT}/src/capture_settings.cpp
    ${REPO_ROOT}/src/shutter_blink.cpp
    ${REPO_ROOT}/src/capture_sweep.cpp
    ${REPO_ROOT}/src/capture_list.cpp
    ${REPO_ROOT}/src/review_model.cpp
    ${REPO_ROOT}/src/review_media.cpp
    ${REPO_ROOT}/src/gpu_frames.cpp)
target_include_directories(dxrcam_core PUBLIC ${REPO_ROOT}/src ${REPO_ROOT}/shaders)
target_include_directories(dxrcam_core PRIVATE ${REPO_ROOT}/third_party/stb)
# The format library (DisplayXR/displayxr-media): the capture metadata is written with it.
include(${REPO_ROOT}/cmake/dxrmedia.cmake)
# camui's core (no graphics API) for the UiInputs -> camui::State mapping.
set(CAMUI_VULKAN OFF CACHE BOOL "" FORCE)
set(CAMUI_PREVIEW OFF CACHE BOOL "" FORCE)
set(CAMUI_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(${REPO_ROOT}/src/ui ${CMAKE_BINARY_DIR}/camui)
find_package(Threads REQUIRED)
target_link_libraries(dxrcam_core PUBLIC dxr_autoconv camui dxrmedia Threads::Threads)

enable_testing()
foreach(t test_convergence test_near_meter test_view_math test_screen_layout test_ui_inputs test_camui_state test_camera_controller
         test_gate test_frame_layout test_host_intents test_rectify
         test_camera_modes test_focus test_rate_limit test_pair_sync test_clip_cadence
         test_refinement test_capture_geometry test_capture_meta test_recording test_thumbnail
         test_still_logic test_capture_settings test_capture_sweep test_capture_list test_review_model test_review_media test_deferred_release
         test_shutter_blink test_gpu_frames test_pixel_aspect test_file_util)
    add_executable(${t} ${t}.cpp)
    target_link_libraries(${t} dxrcam_core)
    add_test(NAME ${t} COMMAND ${t})
endforeach()
target_include_directories(test_capture_sweep PRIVATE ${dxrmedia_SOURCE_DIR}/tests)


# Cross-check against the runtime's own CPU rectifier (HOST TEST ONLY; the app
# never links runtime code, CLAUDE.md rule 1). Off unless a runtime checkout is
# named:  cmake -S tests -B build-host-tests -DDXRCAM_RUNTIME_DIR=/path/to/displayxr-runtime
set(DXRCAM_RUNTIME_DIR "" CACHE PATH "displayxr-runtime checkout for the rectification oracle test (optional)")
if(DXRCAM_RUNTIME_DIR AND EXISTS "${DXRCAM_RUNTIME_DIR}/src/xrt/auxiliary/util/u_stereo_rectify.c")
    add_library(rectify_oracle STATIC ${DXRCAM_RUNTIME_DIR}/src/xrt/auxiliary/util/u_stereo_rectify.c)
    target_include_directories(rectify_oracle PUBLIC
        ${DXRCAM_RUNTIME_DIR}/src/xrt/auxiliary ${DXRCAM_RUNTIME_DIR}/src/xrt/include)
    if(NOT MSVC)
        target_link_libraries(rectify_oracle PUBLIC m)
    endif()
    add_executable(test_rectify_oracle test_rectify_oracle.cpp)
    target_link_libraries(test_rectify_oracle dxrcam_core rectify_oracle)
    if(EXISTS "${DXRCAM_RUNTIME_DIR}/tests/fixtures/stereo_rectify_fixtures.h")
        target_include_directories(test_rectify_oracle PRIVATE ${DXRCAM_RUNTIME_DIR}/tests/fixtures)
        target_compile_definitions(test_rectify_oracle PRIVATE DXRCAM_HAVE_FIXTURES=1)
    endif()
    add_test(NAME test_rectify_oracle COMMAND test_rectify_oracle)
endif()

# Not a test: the depth meter against the true near disparity (docs in the file).
add_executable(meter_sweep meter_sweep.cpp)
target_link_libraries(meter_sweep dxrcam_core)

# Not a test: pictures of Review's common window, before / after (docs in the file).
#   build-host-tests/edgecrop_render <output directory>
add_executable(edgecrop_render edgecrop_render.cpp)
target_link_libraries(edgecrop_render dxrcam_core)
target_include_directories(edgecrop_render PRIVATE ${REPO_ROOT}/third_party/stb)
