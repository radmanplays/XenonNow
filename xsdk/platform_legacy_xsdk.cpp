#include "platform_legacy_xsdk.h"

#include "platform_xsdk.h"
#include "xsdk/log.h"

#include <cstdarg>
#include <cstdio>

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
