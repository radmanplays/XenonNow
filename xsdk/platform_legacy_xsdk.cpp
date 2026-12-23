#include "platform_legacy_xsdk.h"

#include "platform_xsdk.h"
#include "xsdk/log.h"

#include <cstdarg>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>
#include <unistd.h>

namespace {
bool NormalizeLegacyPath(const char* path, std::string& normalized)
{
    if (!path || !*path)
        return false;

    normalized.assign(path);
    if (normalized.compare(0, 5, "game:") == 0)
        normalized.erase(0, 5);

    for (size_t i = 0; i < normalized.size(); ++i) {
        if (normalized[i] == '\\')
            normalized[i] = '/';
    }
    while (!normalized.empty() && normalized[0] == '/')
        normalized.erase(0, 1);
    if (normalized.empty())
        return false;

    // Legacy paths are confined to the title's working directory.
    size_t start = 0;
    while (start < normalized.size()) {
        const size_t end = normalized.find('/', start);
        const size_t length = (end == std::string::npos ? normalized.size() : end) - start;
        if (length == 2 && normalized.compare(start, 2, "..") == 0)
            return false;
        start = end == std::string::npos ? normalized.size() : end + 1;
    }
    return true;
}
} // namespace

void Log(const char* format, ...)
{
    if (!format)
        return;

    char message[512];
    va_list args;
    va_start(args, format);
    const int written = std::vsnprintf(message, sizeof(message), format, args);
    va_end(args);

    if (written < 0)
        return;
    message[sizeof(message) - 1] = '\0';
    xsdk_log_write("%s", message);
}

void Sleep(unsigned int milliseconds)
{
    XenonNowXsdk::SleepMilliseconds(milliseconds);
}

void RandomBytes(void* buffer, size_t length)
{
    if (!buffer && length)
        return;
    if (!XenonNowXsdk::FillRandom(buffer, length)) {
        xsdk_log_write("FATAL: XSDK operating-system random source unavailable");
        std::abort();
    }
}

uint32_t Ms()
{
    return static_cast<uint32_t>(XenonNowXsdk::MonotonicMilliseconds());
}

uint64_t UnixTime()
{
    return XenonNowXsdk::UnixSeconds();
}

bool ReadFileString(const char* path, std::string& text)
{
    std::string normalized;
    return NormalizeLegacyPath(path, normalized) &&
        XenonNowXsdk::ReadFile(normalized.c_str(), text);
}

bool WriteFileString(const char* path, const std::string& text)
{
    std::string normalized;
    return NormalizeLegacyPath(path, normalized) &&
        XenonNowXsdk::WriteFile(normalized.c_str(), text.data(), text.size());
}

bool DeleteFileString(const char* path)
{
    std::string normalized;
    return NormalizeLegacyPath(path, normalized) && unlink(normalized.c_str()) == 0;
}
