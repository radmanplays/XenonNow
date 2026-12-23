cmake_minimum_required(VERSION 3.25)
project(XenonNowXSDKBootstrap LANGUAGES C CXX)\n\nset(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)\nset(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)\nset(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)\nset(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)\nset(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)\nadd_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../third_party/opus" opus-build)

# This is an xsdk-native bring-up target, deliberately separate from the
# existing XDK application until its Win32/D3D9/FFmpeg dependencies are ported.
set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/imgui-xenon")
add_library(imgui STATIC
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp")
target_include_directories(imgui PUBLIC "${IMGUI_DIR}" "${IMGUI_DIR}/backends")
target_compile_definitions(imgui PUBLIC IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS)

add_executable(xenonnow_xsdk_bootstrap
    main.cpp
    platform_xsdk.cpp
    audio_xsdk.cpp
    audio_stream_xsdk.cpp
    "${IMGUI_DIR}/backends/imgui_impl_xsdk.cpp")
target_link_libraries(xenonnow_xsdk_bootstrap PRIVATE imgui Opus::opus)
target_compile_options(xenonnow_xsdk_bootstrap PRIVATE -Wall -Wextra -Werror)
xsdk_add_xex(xenonnow_xsdk_bootstrap TITLE_ID 0x584E4F57 NAME "XenonNow xsdk bring-up")
