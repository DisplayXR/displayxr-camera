# Copyright 2026, The DisplayXR Project and its contributors
# SPDX-License-Identifier: Apache-2.0
#
# dxrcam_nv12: nv12_rows.h, for the recorder and the desktop app (also when that is
# built without the recorder).
include_guard(GLOBAL)
add_library(dxrcam_nv12 STATIC ${CMAKE_CURRENT_LIST_DIR}/nv12_rows.cpp)
target_include_directories(dxrcam_nv12 PUBLIC ${CMAKE_CURRENT_LIST_DIR})
if(MSVC)
    target_compile_options(dxrcam_nv12 PRIVATE /W3 /utf-8)
else()
    # Every pixel of the camera goes through it, also in a debug build.
    target_compile_options(dxrcam_nv12 PRIVATE -Wall -Wextra -O3)
endif()
