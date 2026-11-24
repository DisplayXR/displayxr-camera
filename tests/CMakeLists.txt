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
    ${REPO_ROOT}/src/camera_controller.cpp
    ${REPO_ROOT}/src/camui_state.cpp
    ${REPO_ROOT}/src/frame_layout.cpp
    ${REPO_ROOT}/src/host_intents.cpp
    ${REPO_ROOT}/src/ui_inputs.cpp
    ${REPO_ROOT}/src/view_math.cpp)
target_include_directories(dxrcam_core PUBLIC ${REPO_ROOT}/src)
# camui's core (no graphics API) for the UiInputs -> camui::State mapping.
set(CAMUI_VULKAN OFF CACHE BOOL "" FORCE)
set(CAMUI_PREVIEW OFF CACHE BOOL "" FORCE)
set(CAMUI_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(${REPO_ROOT}/src/ui ${CMAKE_BINARY_DIR}/camui)
find_package(Threads REQUIRED)
target_link_libraries(dxrcam_core PUBLIC dxr_autoconv camui Threads::Threads)

enable_testing()
foreach(t test_convergence test_view_math test_ui_inputs test_camui_state test_camera_controller
         test_gate test_frame_layout test_host_intents)
    add_executable(${t} ${t}.cpp)
    target_link_libraries(${t} dxrcam_core)
    add_test(NAME ${t} COMMAND ${t})
endforeach()
