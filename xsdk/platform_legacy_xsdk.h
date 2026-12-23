#pragma once

// Minimal platform surface used by the portable catalog module on XSDK.
// The XDK build continues to include src/platform.h instead.
void Log(const char* format, ...);
void Sleep(unsigned int milliseconds);
