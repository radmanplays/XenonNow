# Pinned XBMC-360 FFmpeg 1.2 C89 port, compiled with the XSDK PowerPC toolchain.
# The upstream Xbox project files are the authoritative source lists; use the portable
# pthread decoder path and omit the XDK-only Xenon VMX objects.
set(FFMPEG_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../deps/XBMC-360/libraries/ffmpeg")
if(NOT EXISTS "${FFMPEG_ROOT}/libavcodec/h264.c")
    message(FATAL_ERROR "Pinned XBMC-360 FFmpeg source is missing. Check out deps/XBMC-360 in the XSDK workflow.")
endif()

function(xsdk_ffmpeg_project_sources project_file project_dir output_var)
    file(READ "${project_file}" project_text)
    string(REGEX MATCHALL "<ClCompile Include=\"[^\"]+\"" entries "${project_text}")
    set(result)
    foreach(entry IN LISTS entries)
        string(REGEX REPLACE "<ClCompile Include=\"([^\"]+)\"" "\\1" relative_path "${entry}")
        string(REPLACE "\\" "/" relative_path "${relative_path}")
        if(relative_path MATCHES "xbox360/" OR relative_path MATCHES "xb_thread\\.c$" OR relative_path MATCHES "compat_xbox360\\.c$")
            continue()
        endif()
        get_filename_component(source "${relative_path}" ABSOLUTE BASE_DIR "${project_dir}")
        if(EXISTS "${source}")
            list(APPEND result "${source}")
        endif()
    endforeach()
    set(${output_var} "${result}" PARENT_SCOPE)
endfunction()

# The upstream VS project sources contain trailing commas on a handful of
# preprocessor conditionals. MSVC accepted these; GCC does not. Normalize only
# those malformed directives in the generated dependency checkout.
set(FFMPEG_CPU_SOURCE "${FFMPEG_ROOT}/libavutil/cpu.c")
file(READ "${FFMPEG_CPU_SOURCE}" FFMPEG_CPU_TEXT)
foreach(arch PPC X86 ARM MIPS)
    string(REPLACE "#if   ARCH_${arch}," "#if ARCH_${arch}" FFMPEG_CPU_TEXT "${FFMPEG_CPU_TEXT}")
    string(REPLACE "#elif ARCH_${arch}," "#elif ARCH_${arch}" FFMPEG_CPU_TEXT "${FFMPEG_CPU_TEXT}")
endforeach()
string(REPLACE "#endif," "#endif" FFMPEG_CPU_TEXT "${FFMPEG_CPU_TEXT}")
file(WRITE "${FFMPEG_CPU_SOURCE}" "${FFMPEG_CPU_TEXT}")

set(FFMPEG_VCPROJ "${FFMPEG_ROOT}/vcproj")
xsdk_ffmpeg_project_sources(
    "${FFMPEG_VCPROJ}/libavutil/libavutil.vcxproj"
    "${FFMPEG_VCPROJ}/libavutil"
    FFMPEG_AVUTIL_SOURCES)
xsdk_ffmpeg_project_sources(
    "${FFMPEG_VCPROJ}/libavcodec/libavcodec.vcxproj"
    "${FFMPEG_VCPROJ}/libavcodec"
    FFMPEG_AVCODEC_SOURCES)

# FFmpeg's stock pthread frame worker replaces the XBMC-360 XDK thread adapter.
list(APPEND FFMPEG_AVCODEC_SOURCES "${FFMPEG_ROOT}/libavcodec/pthread.c")
list(REMOVE_DUPLICATES FFMPEG_AVCODEC_SOURCES)

add_library(ffmpeg_avutil STATIC ${FFMPEG_AVUTIL_SOURCES})
target_include_directories(ffmpeg_avutil PUBLIC
    "${FFMPEG_ROOT}")
target_compile_definitions(ffmpeg_avutil PRIVATE
    _XBOX WIN32 NDEBUG HAVE_AV_CONFIG_H XENONNOW_XSDK av_always_inline=inline)
target_compile_options(ffmpeg_avutil PRIVATE
    -std=gnu89 -fno-strict-aliasing
    "SHELL:-include ${FFMPEG_ROOT}/config.h -include ${CMAKE_CURRENT_LIST_DIR}/ffmpeg_xsdk_config.h")

add_library(ffmpeg_avcodec STATIC ${FFMPEG_AVCODEC_SOURCES})
target_include_directories(ffmpeg_avcodec PUBLIC
    "${FFMPEG_ROOT}"
    "${FFMPEG_VCPROJ}/external/zlib")
target_compile_definitions(ffmpeg_avcodec PRIVATE
    _XBOX WIN32 NDEBUG HAVE_AV_CONFIG_H XENONNOW_XSDK av_always_inline=inline)
target_compile_options(ffmpeg_avcodec PRIVATE
    -std=gnu89 -fno-strict-aliasing
    "SHELL:-include ${FFMPEG_ROOT}/config.h -include ${FFMPEG_ROOT}/libavutil/intmath.h -include ${CMAKE_CURRENT_LIST_DIR}/ffmpeg_xsdk_config.h")
target_link_libraries(ffmpeg_avcodec PUBLIC ffmpeg_avutil)
