# The format library (DisplayXR stereo media format v1), from its public repo,
# pinned to a tag: https://github.com/DisplayXR/displayxr-media
# Local dev against a checkout: -DDXRMEDIA_SOURCE_DIR=/path/to/displayxr-media
set(DXRMEDIA_GIT_TAG "v1.2.0" CACHE STRING "displayxr-media tag")
set(DXRMEDIA_SOURCE_DIR "" CACHE PATH "local displayxr-media checkout (overrides the tag)")
if(NOT TARGET dxrmedia)
    if(DXRMEDIA_SOURCE_DIR)
        add_subdirectory(${DXRMEDIA_SOURCE_DIR} ${CMAKE_BINARY_DIR}/dxrmedia)
        set(dxrmedia_SOURCE_DIR ${DXRMEDIA_SOURCE_DIR})
    else()
        include(FetchContent)
        FetchContent_Declare(dxrmedia
            GIT_REPOSITORY https://github.com/DisplayXR/displayxr-media.git
            GIT_TAG ${DXRMEDIA_GIT_TAG}
            GIT_SHALLOW TRUE)
        FetchContent_MakeAvailable(dxrmedia)
    endif()
endif()
