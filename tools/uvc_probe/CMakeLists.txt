# Copyright 2026, DisplayXR contributors
# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20)
# Both before project(), where APPLE and MSVC are not defined yet; each is ignored elsewhere.
set(CMAKE_OSX_DEPLOYMENT_TARGET 13.0 CACHE STRING "Oldest macOS the binary runs on")
# One exe that runs on a PC without the Visual C++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
project(uvc_probe CXX)
if(APPLE)
	enable_language(OBJCXX)
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_OBJCXX_STANDARD 17)
set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
	set(CMAKE_BUILD_TYPE Release)
endif()
if(MSVC)
	add_compile_options(/W4 /WX /utf-8)
	add_compile_definitions(_CRT_SECURE_NO_WARNINGS _SILENCE_CXX17_CODECVT_HEADER_DEPRECATION_WARNING)
else()
	add_compile_options(-Wall -Wextra -Werror)
	if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
		add_compile_options(-Wno-dangling-pointer) # false positive on range-for over a braced list
	endif()
endif()

option(UVC_PROBE_SANITIZE "Address and undefined-behaviour sanitizers" OFF)
if(UVC_PROBE_SANITIZE)
	add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all)
	add_link_options(-fsanitize=address,undefined)
endif()

# Pure and portable: no OS calls beyond the C++ library.
add_library(uvc_probe_core STATIC src/uvc_desc.cpp src/media.cpp src/controls.cpp)
target_include_directories(uvc_probe_core PUBLIC src)

if(APPLE)
	add_executable(uvc_probe src/main.cpp src/platform_mac.mm)
	set_source_files_properties(src/platform_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
	target_link_libraries(
		uvc_probe
		PRIVATE uvc_probe_core
			"-framework AVFoundation"
			"-framework CoreMedia"
			"-framework CoreVideo"
			"-framework Foundation"
			"-framework IOKit"
			"-Wl,-sectcreate,__TEXT,__info_plist,${CMAKE_CURRENT_SOURCE_DIR}/src/Info.plist"
		)
elseif(WIN32)
	add_executable(uvc_probe src/main.cpp src/platform_win.cpp)
	target_compile_definitions(uvc_probe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
	target_link_libraries(
		uvc_probe
		PRIVATE uvc_probe_core
			setupapi
			cfgmgr32
			hid
			ole32
			oleaut32
			strmiids
			mfplat
			mf
			mfreadwrite
			mfuuid
			user32
		)
	if(MSVC)
		target_sources(uvc_probe PRIVATE src/uvc_probe.manifest)
	elseif(MINGW)
		target_link_options(uvc_probe PRIVATE -static)
	endif()
endif()

enable_testing()
add_executable(uvc_probe_tests tests/test_core.cpp)
target_link_libraries(uvc_probe_tests PRIVATE uvc_probe_core)
target_compile_definitions(uvc_probe_tests PRIVATE FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
add_test(NAME core COMMAND uvc_probe_tests)
if(TARGET uvc_probe)
	add_test(NAME describe_file COMMAND uvc_probe describe --from-file
		"${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/stereo_camera_synthetic.txt" --raw)
	add_test(NAME list COMMAND uvc_probe list)
	add_test(NAME refuses_unknown COMMAND uvc_probe describe --device dead:beef)
	set_tests_properties(refuses_unknown PROPERTIES WILL_FAIL TRUE)
endif()
