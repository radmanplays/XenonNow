#include "platform_xsdk.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace XenonNowXsdk {

uint64_t MonotonicMilliseconds()
{
    timespec ts{};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return static_cast<uint64_t>(ts.tv_sec) * 1000ULL +
           static_cast<uint64_t>(ts.tv_nsec) / 1000000ULL;
}

uint64_t UnixSeconds()
{
    timespec ts{};
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
        return 0;
    return static_cast<uint64_t>(ts.tv_sec);
}

bool ReadFile(const char* path, std::string& out)
{
    if (!path)
        return false;
    FILE* file = std::fopen(path, "rb");
    if (!file)
        return false;
    out.clear();
    char buffer[4096];
    for (;;) {
        const size_t count = std::fread(buffer, 1, sizeof(buffer), file);
        out.append(buffer, count);
        if (count < sizeof(buffer)) {
            const bool ok = std::feof(file) != 0;
            std::fclose(file);
            return ok;
        }
    }
}

bool WriteFile(const char* path, const void* data, size_t size)
{
    if (!path || (!data && size))
        return false;
    FILE* file = std::fopen(path, "wb");
    if (!file)
        return false;
    const size_t written = size ? std::fwrite(data, 1, size, file) : 0;
    const bool ok = written == size && std::fflush(file) == 0;
    const bool closed = std::fclose(file) == 0;
    return ok && closed;
}

bool FillRandom(void* destination, size_t size)
{
    if (!destination && size)
        return false;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0)
        return false;
    unsigned char* cursor = static_cast<unsigned char*>(destination);
    size_t remaining = size;
    while (remaining) {
        const ssize_t count = read(fd, cursor, remaining);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0) {
            close(fd);
            return false;
        }
        cursor += count;
        remaining -= static_cast<size_t>(count);
    }
    close(fd);
    return true;
}

int ConnectTcp(const char* host, uint16_t port, int timeoutMs)
{
    if (!host || !*host || timeoutMs <= 0)
        return -1;

    char service[6];
    std::snprintf(service, sizeof(service), "%u", static_cast<unsigned>(port));
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* addresses = nullptr;
    if (getaddrinfo(host, service, &hints, &addresses) != 0)
        return -1;

    int connected = -1;
    for (addrinfo* address = addresses; address; address = address->ai_next) {
        int fd = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (fd < 0)
            continue;

        timeval timeout{};
        timeout.tv_sec = timeoutMs / 1000;
        timeout.tv_usec = (timeoutMs % 1000) * 1000;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

        if (connect(fd, address->ai_addr, address->ai_addrlen) == 0) {
            connected = fd;
            break;
        }
        close(fd);
    }
    freeaddrinfo(addresses);
    return connected;
}

void CloseSocket(int socketFd)
{
    if (socketFd >= 0)
        close(socketFd);
}

} // namespace XenonNowXsdk
