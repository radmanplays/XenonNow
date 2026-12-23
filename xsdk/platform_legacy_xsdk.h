#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// Small legacy platform surface used by portable application modules on XSDK.
// The original XDK build continues to include src/platform.h.
void Log(const char* format, ...);
void Sleep(unsigned int milliseconds);
void RandomBytes(void* buffer, size_t length);
uint32_t Ms();
uint64_t UnixTime();

bool ReadFileString(const char* path, std::string& text);
bool WriteFileString(const char* path, const std::string& text);
bool DeleteFileString(const char* path);

#define DeleteFileA(path) DeleteFileString(path)
