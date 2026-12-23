# XSDK migration

## Status

This branch is the start of the XSDK migration. It is **not yet an XSDK build of XenonNow**. The existing XDK
workflow and source remain unchanged so that the working implementation is not replaced by a non-building stub.

Target: RGH/JTAG Xbox 360. The output will be an unsigned homebrew `.xex` produced by XSDK's ELF-to-XEX packer.
The Microsoft XDK, Visual Studio 2010 ISO, XDK compiler, `imagexex.exe`, and the retail-key post-processing step
must not be required by the final XSDK build.

## Existing XDK coupling

The current build is not just using the XDK as a compiler:

- `build.cmd`, `tools/build_ffmpeg.py` and `tools/build_opus.py` use the Jul12 MSVC compiler, librarian,
  XDK include directories and XDK import libraries.
- `src/platform.*`, `src/main.cpp`, `src/input.cpp`, `src/net.cpp` use Win32/XDK threads, events, timing,
  files, XInput, XNet, socket extensions and XEX launching.
- `src/audio.cpp` uses XAudio2 and its voice interfaces.
- `src/ui.cpp`, `src/draw.cpp` and `src/images.cpp` use the D3D9/D3DX9 COM interfaces, runtime shader
  compilation, D3D textures, texture locking, and D3DX image decode/save.
- `src/video.cpp` and the FFmpeg pthread integration use pthreads-win32 and XDK thread placement.
- `tools/fetch_deps.cmd` and its build scripts are Windows-specific.

## XSDK replacements

| Existing subsystem | XSDK direction | Work still required |
|---|---|---|
| Compiler and linker | `powerpc-xsdk-elf-gcc/g++`, CMake toolchain, `xsdk_add_xex` | Add the title CMake target and remove the XDK build path from the new workflow. |
| Threads and synchronization | POSIX pthreads / XSDK thread placement | Replace Win32 event/critical-section usage and tune placement for networking, UI, audio and H.264 workers. |
| Time and entropy | `clock_gettime`, `getentropy` | Replace performance-counter and XNet random calls; update mbedTLS configuration. |
| Networking | POSIX sockets, `getaddrinfo`, XSDK's XAM network startup | Port DNS, socket options, polling and timeout handling; remove WSA/XNet wrappers. |
| Controller | `XamInputGetState` / `INPUT_STATE` from XSDK | Replace XInput data structures/constants and update all controller readers. |
| Audio output | `xsdk_audio_open`, `xsdk_audio_next_frame`, `xsdk_audio_queue_frame` | Convert decoded Opus PCM to the XSDK render driver's 48 kHz, six-channel, big-endian float frames. |
| GPU and presentation | XSDK GPU, shader, texture and present APIs | Replace D3D9 renderer, vertex declarations, state changes, texture uploads and frame presentation. |
| Shaders | HLSL/GLSL compiled by XSDK's xost shader toolchain | Move runtime D3DX shader strings into build-time shader files and verify shader semantics. |
| Images | XSDK texture uploads plus a portable JPEG/PNG decoder/encoder | Replace D3DX in-memory decode and screenshot export. |
| Dependencies | GCC-built mbedTLS, FFmpeg and Opus | Port build flags, source lists, threading, VMX128 assembly/intrinsics and static linking. |

## Required migration order

1. Establish a reproducible Linux CI toolchain build using a pinned XSDK revision.
2. Port the platform, thread, time, file and networking interfaces.
3. Port Opus output to the XSDK audio render driver.
4. Port the D3D9 renderer and image path to XSDK GPU/shader/texture APIs.
5. Port FFmpeg, VMX128 code and all third-party dependencies to the GCC toolchain.
6. Add the XenonNow CMake target, link the complete application, and package the XEX with `xsdk_add_xex`.
7. Remove the XDK workflow only after the XSDK build succeeds and the generated XEX has been smoke-tested on RGH/JTAG hardware.

A workflow that only builds XSDK or its sample titles does not count as a XenonNow build. The migration is complete
only when the workflow compiles XenonNow's application sources and uploads `XenonNow.xex`.
