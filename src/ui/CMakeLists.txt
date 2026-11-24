# camui — the DisplayXR Camera UI module. Builds standalone
# (cmake -S src/ui -B build-ui) or via add_subdirectory from the app.
cmake_minimum_required(VERSION 3.21)
project(camui LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(CAMUI_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(CAMUI_FONT_DIR "${CAMUI_REPO}/third_party/inter/ui")
set(CAMUI_STB_DIR "${CAMUI_REPO}/third_party/stb")

option(CAMUI_VULKAN "Build the Vulkan backend (camui_vk)" ON)
if(ANDROID)
	option(CAMUI_PREVIEW "Build the uipreview host tool" OFF)
	option(CAMUI_TESTS "Build the host unit tests" OFF)
else()
	option(CAMUI_PREVIEW "Build the uipreview host tool" ON)
	option(CAMUI_TESTS "Build the host unit tests" ON)
endif()

# ── fonts, embedded ──
file(GLOB CAMUI_FONTS "${CAMUI_FONT_DIR}/Inter-*-*.ttf")
set(CAMUI_FONTS_CPP "${CMAKE_CURRENT_BINARY_DIR}/camui_fonts.cpp")
add_custom_command(
	OUTPUT "${CAMUI_FONTS_CPP}"
	COMMAND ${CMAKE_COMMAND} -DFONT_DIR=${CAMUI_FONT_DIR} -DOUT=${CAMUI_FONTS_CPP}
	        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_fonts.cmake"
	DEPENDS ${CAMUI_FONTS} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_fonts.cmake"
	COMMENT "camui: embedding Inter")

# ── core: no graphics API, no camera, no OpenXR ──
add_library(camui STATIC ui.cpp painter.cpp text.cpp icons.cpp "${CAMUI_FONTS_CPP}")
target_include_directories(camui PUBLIC include PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CAMUI_STB_DIR}")
if(MSVC)
	target_compile_options(camui PRIVATE /W4)
else()
	target_compile_options(camui PRIVATE -Wall -Wextra -Wno-unused-function)
endif()

# ── Vulkan backend ──
if(CAMUI_VULKAN)
	add_library(camui_vk STATIC vk_renderer.cpp)
	target_include_directories(camui_vk PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
	target_link_libraries(camui_vk PUBLIC camui)
	if(NOT ANDROID)
		find_package(Vulkan REQUIRED)
		target_link_libraries(camui_vk PUBLIC Vulkan::Headers)
	endif()
endif()

# ── host tools ──
if(CAMUI_PREVIEW AND CAMUI_VULKAN)
	add_executable(uipreview tools/uipreview.cpp tools/scenes.cpp)
	target_include_directories(uipreview PRIVATE "${CAMUI_STB_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
	target_link_libraries(uipreview PRIVATE camui_vk Vulkan::Vulkan)
	target_compile_definitions(uipreview PRIVATE CAMUI_REPO="${CAMUI_REPO}")
endif()

if(CAMUI_TESTS)
	enable_testing()
	add_executable(camui_tests tests/test_ui.cpp tools/scenes.cpp)
	target_include_directories(camui_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
	target_link_libraries(camui_tests PRIVATE camui)
	add_test(NAME camui_tests COMMAND camui_tests)
endif()
