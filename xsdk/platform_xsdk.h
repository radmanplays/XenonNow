#pragma once

#include <cstddef>
#include <cstdint>
#include <pthread.h>
#include <sys/socket.h>
#include <string>
#include "xsdk/kernel.h"

// POSIX-facing services used by the XSDK application port.
namespace XenonNowXsdk {
uint64_t MonotonicMilliseconds();
uint64_t MonotonicMicroseconds();
uint64_t UnixSeconds();
void SleepMilliseconds(uint32_t milliseconds);
bool ReadFile(const char* path, std::string& out);
bool WriteFile(const char* path, const void* data, size_t size);
bool FillRandom(void* destination, size_t size);

// timeoutMs bounds each TCP connect attempt after DNS resolution.
int ConnectTcp(const char* host, uint16_t port, int timeoutMs);
void CloseSocket(int socketFd);

// The current XSDK POSIX socket layer exposes IPv4 only.
struct UdpEndpoint { sockaddr_storage address; socklen_t length; };
int CreateUdpSocket(int addressFamily = AF_INET);
bool BindUdpSocket(int socketFd, uint16_t port);
bool ResolveUdpEndpoint(const char* host, uint16_t port, UdpEndpoint& endpoint);
int SendUdpTo(int socketFd, const void* data, size_t size, const UdpEndpoint& endpoint);
int ReceiveUdpFrom(int socketFd, void* buffer, size_t capacity, int timeoutMs, UdpEndpoint& endpoint);

struct Mutex {
    pthread_mutex_t native;
    bool initialized;
};

bool InitializeMutex(Mutex& mutex);
void DestroyMutex(Mutex& mutex);
void LockMutex(Mutex& mutex);
void UnlockMutex(Mutex& mutex);

struct ControllerState {
    uint32_t packetNumber;
    uint16_t buttons;
    uint8_t leftTrigger;
    uint8_t rightTrigger;
    int16_t leftX, leftY, rightX, rightY;
};
bool PollController(uint32_t userIndex, ControllerState& state);
}
