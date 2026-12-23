#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// Small POSIX-facing platform surface for the XenonNow xsdk port.
// These wrappers intentionally do not include Win32/XDK headers.
namespace XenonNowXsdk {
uint64_t MonotonicMilliseconds();
uint64_t UnixSeconds();
bool ReadFile(const char* path, std::string& out);
bool WriteFile(const char* path, const void* data, size_t size);
bool FillRandom(void* destination, size_t size);
int ConnectTcp(const char* host, uint16_t port, int timeoutMs);
void CloseSocket(int socketFd);
}
