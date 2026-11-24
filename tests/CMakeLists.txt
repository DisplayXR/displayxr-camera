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
    ${REPO_ROOT}/src/touch.cpp
    ${REPO_ROOT}/src/ui_inputs.cpp
    ${REPO_ROOT}/src/view_math.cpp)
target_include_directories(dxrcam_core PUBLIC ${REPO_ROOT}/src)
target_link_libraries(dxrcam_core PUBLIC dxr_autoconv)

enable_testing()
foreach(t test_convergence test_view_math test_touch test_ui_inputs)
    add_executable(${t} ${t}.cpp)
    target_link_libraries(${t} dxrcam_core)
    add_test(NAME ${t} COMMAND ${t})
endforeach()
