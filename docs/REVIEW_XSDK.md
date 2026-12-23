# XSDK port review and release gate

## Scope and status

This is an incremental review log for the `xsdk-port` branch. It is not a declaration that the complete XenonNow application has been ported or that the branch is release-ready.

The XSDK executable currently built by CI is a bring-up program. It exercises XSDK display/presentation, the ImGui backend, controller input, the standalone Opus worker, TLS and HTTPS compilation. It does not compile or link the existing application under `src/`.

## Confirmed architecture gap

The original application remains an XDK/Win32 application:

- `src/main.cpp`, `src/platform.cpp`, `src/platform.h`: XDK launch/relaunch, Win32 threads/events/critical sections/files, XInput, XNet and Winsock.
- `src/net.cpp`, `src/http.cpp`, `src/ws.cpp`, `src/webrtc.cpp`, `src/sctp.cpp`: original TLS, proxy, WebSocket, ICE, DTLS-SRTP and SCTP stack, coupled to the old platform/network APIs.
- `src/audio.cpp`: XAudio2 output and Opus decode worker.
- `src/video.cpp`: Xbox-specific FFmpeg 1.2 / XBMC-360 H.264 decoder, VMX128 and pthread-affinity patches.
- `src/ui.cpp`, `src/draw.cpp`, `src/images.cpp`, `src/overlay.cpp`: D3D9/D3DX9 rendering, shader compilation, texture creation and image decoding.

The current XSDK CMake target does not include these files. Therefore the successful XSDK CI build is not evidence that the actual GeForce NOW client works on XSDK.

## Review findings addressed in the XSDK adapters

### HTTPS request adapter

The XSDK HTTPS adapter has been hardened incrementally:

- Rejects malformed HTTP methods and host names.
- Removes URL fragments from request targets and rejects whitespace/control characters in paths.
- Validates HTTP status codes rather than accepting a permissive integer conversion.
- Parses Content-Length as decimal digits and rejects malformed or incomplete lengths.
- Handles bodyless HEAD, 204 and 304 responses.
- Validates header names and values, blocks caller overrides of Host, Content-Length, Transfer-Encoding and Connection, and rejects control characters in Content-Type.

Remaining work: add parser-focused tests; handle interim 1xx responses; define and test duplicate/conflicting response framing headers; validate chunk extensions and trailer fields fully; test timeout and peer-close behavior against the actual XSDK socket/TLS implementation; integrate with the application's auth/API code and proxy/redirect behavior.

### Opus audio adapter

The standalone XSDK Opus worker now limits queued audio by both packet count and decoded sample duration, rejects oversized/invalid packets before enqueueing, and reports the peak queued duration since the last stats read.

Remaining work: test sequence wraparound, burst loss, queue-overflow behavior, stop/start races and actual console audio latency; connect the worker to the WebRTC audio callback; verify channel layout and audio device behavior on hardware.

### TLS adapter

The TLS adapter requires certificate verification and hostname verification and uses caller-supplied CA material. Its lifecycle cleanup is guarded against double-free.

Remaining work: test handshake/read/write timeout behavior, reconnect lifecycle, CA bundle validity and clock/certificate-date behavior on console. This is TLS for HTTPS and is not the DTLS-SRTP implementation required by WebRTC.

## Full application migration still required

- Port the platform contract and startup/shutdown lifecycle.
- Migrate API/authentication, account/session and catalog flows to the XSDK HTTP transport.
- Port WebSocket signalling.
- Port UDP socket lifecycle, ICE/STUN checks, DTLS-SRTP, RTP and SCTP; verify the XSDK networking APIs support the needed socket options and packet behavior.
- Connect the Opus decoder to received audio packets.
- Port or replace the Xbox-specific FFmpeg/H.264 decoder and validate performance on Xenon hardware.
- Replace D3D9/D3DX9 UI, overlay, image decode and texture paths with XSDK GPU/presentation and supported texture APIs.
- Port controller mapping and settings/persistence.
- Build the complete application XEX and test startup, sign-in, library, session start/stop, streaming, audio, video, input, suspend/quit and error paths on RGH/JTAG hardware.

## Release gate

Do not call the port complete or distribute the bring-up XEX as the full client until all of the following are true:

1. The XSDK CMake target builds the real application sources, not only the bring-up program.
2. CI produces a clearly named full-client XEX artifact.
3. Automated tests cover HTTP parsing, URL handling, packet queueing and other host-testable logic.
4. A complete source review has no unresolved release-blocking findings.
5. The user has tested the full XEX on RGH/JTAG hardware using a documented checklist.

Hardware-only validation cannot be substituted by a successful cross-build.


### Legacy HTTP API bridge (incremental)

A compatibility implementation for the legacy `src/http.h` surface now exists in `xsdk/http_legacy_xsdk.cpp` and is included in the XSDK bring-up compilation. It converts the six pinned DER roots already maintained in `src/ca_roots.h` into a PEM bundle, keeps the legacy request/response/progress callback shape, and delegates direct HTTPS requests to the hardened XSDK transport. The URL split and URL-encoding helpers are also exposed with the legacy names.

This is not yet a full application integration: the current bootstrap `main.cpp` does not call the legacy API bridge, and the original `src/http.cpp` is still not part of the XSDK target. API proxy transport remains deliberately fail-closed: a configured non-empty proxy returns an error and does not fall back to a direct connection. The bridge also still needs request/response integration tests and a follow-up review of lock ownership and initialization-failure handling.


### Portable application modules brought into the XSDK build

The XSDK target now compiles the existing catalog implementation together with its JSON parser, QR encoder and WebRTC SDP parser. The catalog source uses a narrow conditional platform header on XSDK; the XDK build still includes the original platform header. Logging and sleep are supplied by `platform_legacy_xsdk.cpp`, while HTTP calls resolve through the new legacy HTTP bridge.

This is compile-level integration only: the bootstrap entry point does not yet invoke catalog/auth/session flows, and no UI currently exposes them. The original source modules have not yet been exhaustively audited for parser correctness, provider API compatibility or runtime behavior on console. Host-side unit test source for JSON, QR and SDP has been added under `tests/portable_tests.cpp`; it is not CI-validated until the host test step is wired into the workflow and passes.


### Settings and legacy file compatibility

The original `src/settings.cpp` is now compiled in the XSDK target. Its settings names, defaults, validation and save format are preserved. The XSDK legacy-platform shim provides monotonic milliseconds, wall-clock seconds, OS-backed random bytes, logging, sleep, and relative file read/write/delete operations. Xbox `game:\\` paths are mapped into the title's current working directory; paths containing a parent-directory component are rejected.

This path mapping still needs validation on real XSDK storage and RGH/JTAG hardware. Random-source failure is logged and currently requires a fail-closed follow-up so cryptographic callers cannot proceed with an all-zero buffer. API proxy support remains unavailable and fails closed through `HttpSetProxy`.


### TLS handshake retries and WebSocket protocol validation

The XSDK TLS client now retries mbedTLS handshake WANT_READ/WANT_WRITE states while polling the socket until a monotonic connection deadline, rather than treating the first nonblocking step as a handshake failure. Certificate-chain and hostname verification remain mandatory.

The WebSocket implementation now validates the RFC 6455 server accept digest, HTTP/1.1 101 status, Upgrade/Connection headers, and exact selected subprotocol. Its frame reader rejects masked server frames, reserved bits, invalid opcodes, non-canonical extended lengths, oversized payloads, and malformed fragmentation/control-frame combinations; ping frames receive a pong. The HTTP upgrade parser has been separated into `src/ws_protocol.cpp` and is covered by host regression tests including the RFC example accept value, incorrect digest/protocol, duplicate required header, refused status and control-byte cases.

The complete client still does not call `GfnRun()` from the XSDK entry point. The WebSocket/TLS path is a reusable core component; it is not evidence that the full NVIDIA login, session negotiation, ICE, DTLS-SRTP and media pipeline is running.
