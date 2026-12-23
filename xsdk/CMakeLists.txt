cmake_minimum_required(VERSION 3.25)
project(XenonNowXSDK LANGUAGES C CXX)

include("${CMAKE_CURRENT_SOURCE_DIR}/ffmpeg.cmake")

set(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../third_party/opus" opus-build)

set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(DISABLE_PACKAGE_CONFIG_AND_INSTALL ON CACHE BOOL "" FORCE)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../third_party/mbedtls-xenon" mbedtls-build)

# WebRTC requires DTLS use_srtp (RFC 5764). The XSDK fork supports this extension,
# but it is opt-in in its configuration.
if(TARGET mbedtls)
    target_compile_definitions(mbedtls PUBLIC MBEDTLS_SSL_DTLS_SRTP)
endif()

# Keep the original XDK application and its D3D9/FFmpeg implementation untouched.
set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/imgui-xenon")
add_library(imgui STATIC
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp")
target_include_directories(imgui PUBLIC "${IMGUI_DIR}" "${IMGUI_DIR}/backends")
target_compile_definitions(imgui PUBLIC IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS)

# Platform, TLS/HTTPS, audio, and portable application logic are collected into
# a reusable library so the future full-client entry point does not duplicate
# the bring-up plumbing.
add_library(xenonnow_core STATIC
    platform_xsdk.cpp
    platform_legacy_xsdk.cpp
    audio_xsdk.cpp
    audio_stream_xsdk.cpp
    tls_xsdk.cpp
    http_xsdk.cpp
    http_protocol.cpp
    http_legacy_xsdk.cpp
    "../src/catalog.cpp"
    "../src/settings.cpp"
    "../src/json.cpp"
    "../src/qr.cpp"
    "../src/sdp.cpp"
    "../src/ws_protocol.cpp"
    "../src/input.cpp"
    "../src/sctp.cpp"
    "../src/webrtc.cpp"
    "../src/net_xsdk.cpp"
    "../src/ws.cpp"
    "../src/gfn.cpp"
    "../src/overlay.cpp"
    ui_xsdk.cpp
    "../src/video.cpp"
    audio_compat_xsdk.cpp
    update_xsdk.cpp)
target_compile_definitions(xenonnow_core PRIVATE XENONNOW_XSDK=1)
target_include_directories(xenonnow_core PRIVATE "${IMGUI_DIR}" "${IMGUI_DIR}/backends")
target_link_libraries(xenonnow_core PUBLIC Opus::opus mbedtls mbedx509 mbedcrypto ffmpeg_avcodec ffmpeg_avutil)
target_compile_options(xenonnow_core PRIVATE -Wall -Wextra -Werror)

# XSDK application shell around the shared XenonNow login/catalog/session flow.
# H.264 decode uses the portable FFmpeg path; decoded YUV frames are converted and uploaded
# to an XSDK texture by the UI renderer. Audio/video timing still needs device validation.
add_executable(xenonnow_xsdk_client
    app_main.cpp
    "${IMGUI_DIR}/backends/imgui_impl_xsdk.cpp")
target_link_libraries(xenonnow_xsdk_client PRIVATE xenonnow_core imgui)
target_compile_definitions(xenonnow_xsdk_client PRIVATE XENONNOW_XSDK=1)
target_compile_options(xenonnow_xsdk_client PRIVATE -Wall -Wextra -Werror)
xsdk_add_xex(xenonnow_xsdk_client TITLE_ID 0x584E4F57 NAME "XenonNow XSDK client")
