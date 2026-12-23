#include "platform_legacy_xsdk.h"

#undef closesocket
#undef WSAGetLastError
#undef WSAETIMEDOUT
#undef setsockopt
#undef getsockopt
#undef select
#undef ioctlsocket

#include "platform_xsdk.h"
#include "xsdk/log.h"

#include <cstdlib>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/time.h>
#include <fcntl.h>


int XsdkSetSockOpt(int socketFd, int level, int option,
                   const char* value, socklen_t valueLength)
{
    if (!value)
        return ::setsockopt(socketFd, level, option, value, valueLength);
    if ((option == SO_RCVTIMEO || option == SO_SNDTIMEO) &&
        valueLength == sizeof(uint32_t)) {
        uint32_t milliseconds = 0;
        std::memcpy(&milliseconds, value, sizeof(milliseconds));
        timeval timeout{};
        timeout.tv_sec = milliseconds / 1000;
        timeout.tv_usec = static_cast<suseconds_t>(milliseconds % 1000) * 1000;
        return ::setsockopt(socketFd, level, option, &timeout, sizeof(timeout));
    }
    return ::setsockopt(socketFd, level, option, value, valueLength);
}

int XsdkGetSockOpt(int socketFd, int level, int option,
                   char* value, int* valueLength)
{
    if (!valueLength)
        return -1;
    socklen_t nativeLength = static_cast<socklen_t>(*valueLength);
    const int result = ::getsockopt(socketFd, level, option, value, &nativeLength);
    *valueLength = static_cast<int>(nativeLength);
    return result;
}

int XsdkSelect(int, fd_set* readSet, fd_set* writeSet,
               fd_set* errorSet, timeval* timeout)
{
    int maxFd = -1;
    for (int fd = 0; fd < FD_SETSIZE; ++fd) {
        if ((readSet && FD_ISSET(fd, readSet)) ||
            (writeSet && FD_ISSET(fd, writeSet)) ||
            (errorSet && FD_ISSET(fd, errorSet)))
            maxFd = fd;
    }
    return ::select(maxFd + 1, readSet, writeSet, errorSet, timeout);
}

int XsdkIoctlSocket(int socketFd, long command, unsigned long* value)
{
    if (command == FIONBIO) {
        if (!value)
            return -1;
        const int flags = fcntl(socketFd, F_GETFL, 0);
        if (flags < 0)
            return -1;
        const int updated = *value ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
        return fcntl(socketFd, F_SETFL, updated);
    }
    return ioctl(socketFd, command, value);
}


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
