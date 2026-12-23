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


## Bring-up work added

The branch now has an isolated `xsdk/` CMake project and
`.github/workflows/build-xsdk.yml`. The workflow builds the xsdk GCC toolchain,
builds `libxsdk.a`, compiles the xsdk-native Dear ImGui backend and packages
`xenonnow_xsdk_bootstrap.xex`. The bootstrap exercises GPU initialization,
720p presentation, controller navigation and ImGui rendering. It is intentionally
labelled a bring-up executable: it does not contain XenonNow's catalogue,
authentication, GeForce NOW networking, WebRTC, Opus or H.264 playback.

The workflow pins xsdk to `9e6de98f6b5d737bce0fecd2864edae94bdd2637` and uses
the `xenon` branch of `xenosworks/imgui-xenon`. The generated XEX is a CI
artifact for inspection; CI cannot prove it runs on an RGH/JTAG console.

## Next implementation work

1. Introduce an XSDK platform implementation for logging, monotonic time,
   wall-clock time, entropy, files, POSIX sockets and pthread synchronization.
2. Port controller handling to `INPUT_STATE` and keep the existing input packet
   serialization unchanged.
3. Replace the XAudio2 output backend with SDL-xenon's audio device or FAudio-xenon,
   preserving the Opus jitter buffer and queue/underrun policy.
4. Replace the D3D9 drawing and image paths with XSDK GPU textures and the
   ImGui XSDK backend; this requires rebuilding the current UI screens rather
   than compiling the existing D3D9 implementation.
5. Port and validate FFmpeg and the VMX code, then integrate WebRTC and stream
   rendering before calling the application port complete.

## Platform adapter implementation

The `xsdk/platform_xsdk.*` layer now provides monotonic and wall-clock time,
interrupt-resilient sleep, binary file read/write, random-byte acquisition from
`/dev/urandom`, POSIX TCP sockets, and pthread mutex lifecycle/locking helpers.
The TCP connector switches sockets to nonblocking mode while connecting, waits
for writability with `poll`, checks `SO_ERROR`, then restores the original
descriptor flags and applies send/receive timeouts. The connect timeout applies
to each resolved address attempt; DNS resolution itself is still blocking.

The bootstrap CMake target now compiles this adapter, so the cross-compiler
checks it rather than leaving it as unbuilt source. These helpers are still
not wired into the legacy `src/` application code; they are the first portable
platform seam for that integration.

Controller reads are now routed through `XenonNowXsdk::PollController`, which
copies XAM's packet number, button mask, triggers and four analog axes into a
platform-neutral state structure. The bootstrap converts that structure to
the XSDK gamepad type expected by the ImGui backend. This validates the
controller seam independently of the legacy XInput code.

## Native audio output seam

Added `xsdk/audio_xsdk.*` to open and close the XSDK audio render driver and
submit interleaved signed 16-bit stereo PCM. The adapter converts 48 kHz input
into XSDK's 256-sample, six-channel planar float frames, placing stereo in the
front-left/front-right channels and explicitly silencing center, LFE and rear
channels. Partial final frames are zero-padded. This is an output-format
adapter only: the existing Opus packet queue, decoder thread, jitter/FEC logic
and audio statistics have not yet been ported or linked.
\n\n## Opus stream decoder port\n\nThe XSDK target now builds pinned upstream Opus 1.5.2 as a static library and includes an XSDK-native audio stream worker. The worker accepts sequenced Opus payloads, bounds its packet queue, decodes 48 kHz stereo frames, applies Opus in-band FEC for short packet gaps and packet-loss concealment for earlier gaps, prebuffers 80 ms, and feeds the native XSDK audio output. Its lifecycle and packet/statistics API are separate from the legacy XAudio2 implementation. The audio output adapter now carries partial 256-sample blocks across packet boundaries rather than padding each packet, preventing packet-boundary sample loss. The new worker is compiled into the bring-up target; the legacy WebRTC callback is not yet wired to it.\n
## Opus stream decoder port

The XSDK target builds pinned upstream Opus 1.5.2 as a static library and
includes an XSDK-native audio stream worker. The worker accepts sequenced Opus
payloads, bounds its packet queue, decodes 48 kHz stereo frames, applies
in-band FEC for short packet gaps and packet-loss concealment for earlier
gaps, prebuffers 80 ms, and feeds the native XSDK audio output. Its lifecycle,
packet and statistics API are separate from the legacy XAudio2 implementation.
The worker is compiled into the bring-up target, but the legacy WebRTC audio
callback is not yet wired to it.

The PCM output adapter retains incomplete 256-sample blocks across Opus packet
boundaries, avoiding the padding and sample loss that would occur if each
network packet were independently rounded to an XSDK audio frame.

## Datagram networking adapter

The platform layer now exposes IPv4 UDP socket creation, wildcard binding,
DNS endpoint resolution, datagram send, and poll-based receive with a
caller-supplied wait limit. IPv6 is intentionally not advertised because the
current XSDK socket headers do not expose the IPv6 address-family definitions. These primitives are suitable foundations for ICE,
DTLS and RTP. The legacy WebRTC implementation still needs to be adapted to
this interface. The adapter is IPv4-only until the SDK socket layer exposes
IPv6 definitions.

## Verified-TLS client foundation

Added an XSDK-facing Mbed TLS client wrapper with system entropy from
`/dev/urandom`, CA-chain parsing, hostname verification, required certificate
verification, a bounded TCP connect attempt, and TLS read/write/close methods.
The XSDK build now checks out the XenosWorks Mbed TLS port and builds its
static crypto, X.509 and TLS libraries alongside Opus. This is a reusable
secure-transport foundation; the existing GeForce NOW HTTPS and WebRTC DTLS
flows have not yet been migrated to it, and callers must provide the intended
CA bundle.


## HTTPS request transport foundation

Added `xsdk/http_xsdk.*` to the XSDK target. It builds an HTTPS/1.1 request
over the verified TLS client, supports caller-provided headers and request
bodies, limits response memory, parses status and Location headers, and
decodes chunked responses or validates Content-Length. The CA bundle is
provided by the caller so trust roots remain an explicit application policy.
This is not yet a replacement for `src/http.cpp`: proxy support, redirects,
legacy API call integration, cancellation and the full NVIDIA login/session
flow remain to be ported. The HTTPS source is currently awaiting a clean
cross-build after its first compile exposed a missing fixed-width integer
include.
