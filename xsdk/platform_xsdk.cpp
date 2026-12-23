#include "platform_xsdk.h"

#include <cerrno>
#include <cstdio>
#include <ctime>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include "xsdk/kernel.h"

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

void SleepMilliseconds(uint32_t milliseconds)
{
    timespec request{};
    request.tv_sec = milliseconds / 1000;
    request.tv_nsec = static_cast<long>(milliseconds % 1000) * 1000000L;
    while (nanosleep(&request, &request) != 0 && errno == EINTR) {}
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
            const bool closed = std::fclose(file) == 0;
            return ok && closed;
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
    const bool flushed = written == size && std::fflush(file) == 0;
    const bool closed = std::fclose(file) == 0;
    return flushed && closed;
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

        const int originalFlags = fcntl(fd, F_GETFL, 0);
        if (originalFlags < 0 || fcntl(fd, F_SETFL, originalFlags | O_NONBLOCK) < 0) {
            close(fd);
            continue;
        }

        int result = connect(fd, address->ai_addr, address->ai_addrlen);
        if (result != 0 && errno == EINPROGRESS) {
            pollfd descriptor{};
            descriptor.fd = fd;
            descriptor.events = POLLOUT;
            do {
                result = poll(&descriptor, 1, timeoutMs);
            } while (result < 0 && errno == EINTR);
            if (result > 0) {
                int socketError = 0;
                socklen_t errorSize = sizeof(socketError);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &socketError, &errorSize) != 0 ||
                    socketError != 0) {
                    result = -1;
                } else {
                    result = 0;
                }
            } else {
                result = -1;
            }
        }

        if (result == 0 && fcntl(fd, F_SETFL, originalFlags) == 0) {
            timeval timeout{};
            timeout.tv_sec = timeoutMs / 1000;
            timeout.tv_usec = (timeoutMs % 1000) * 1000;
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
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

bool InitializeMutex(Mutex& mutex)
{
    mutex.initialized = pthread_mutex_init(&mutex.native, nullptr) == 0;
    return mutex.initialized;
}

void DestroyMutex(Mutex& mutex)
{
    if (mutex.initialized) {
        pthread_mutex_destroy(&mutex.native);
        mutex.initialized = false;
    }
}

void LockMutex(Mutex& mutex)
{
    if (mutex.initialized)
        pthread_mutex_lock(&mutex.native);
}

void UnlockMutex(Mutex& mutex)
{
    if (mutex.initialized)
        pthread_mutex_unlock(&mutex.native);
}

bool PollController(uint32_t userIndex, ControllerState& state)
{
    INPUT_STATE input{};
    if (XamInputGetState(userIndex, 0, &input) != ERROR_SUCCESS)
        return false;
    state.packetNumber = input.packet_number;
    state.buttons = input.gamepad.buttons;
    state.leftTrigger = input.gamepad.left_trigger;
    state.rightTrigger = input.gamepad.right_trigger;
    state.leftX = input.gamepad.thumb_lx;
    state.leftY = input.gamepad.thumb_ly;
    state.rightX = input.gamepad.thumb_rx;
    state.rightY = input.gamepad.thumb_ry;
    return true;
}

} // namespace XenonNowXsdk
