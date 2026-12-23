#pragma once

#include <cstddef>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

typedef int SOCKET;
typedef uint32_t DWORD;
typedef int32_t LONG;
typedef int BOOL;

#ifndef FD_SETSIZE
#define FD_SETSIZE 64
typedef struct {
    uint32_t bits[(FD_SETSIZE + 31) / 32];
} fd_set;
#define FD_ZERO(setPtr) std::memset((setPtr), 0, sizeof(*(setPtr)))
#define FD_SET(fd, setPtr) ((setPtr)->bits[(unsigned)(fd) / 32] |= (1U << ((unsigned)(fd) % 32)))
#define FD_CLR(fd, setPtr) ((setPtr)->bits[(unsigned)(fd) / 32] &= ~(1U << ((unsigned)(fd) % 32)))
#define FD_ISSET(fd, setPtr) (((setPtr)->bits[(unsigned)(fd) / 32] & (1U << ((unsigned)(fd) % 32))) != 0)
#endif
typedef struct in_addr IN_ADDR;

#ifndef INVALID_SOCKET
#define INVALID_SOCKET (-1)
#endif
#ifndef SOCKET_ERROR
#define SOCKET_ERROR (-1)
#endif
#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif

struct XINPUT_GAMEPAD {
    uint16_t wButtons;
    uint8_t bLeftTrigger;
    uint8_t bRightTrigger;
    int16_t sThumbLX;
    int16_t sThumbLY;
    int16_t sThumbRX;
    int16_t sThumbRY;
};

int XsdkSetSockOpt(int socketFd, int level, int option,
                   const char* value, socklen_t valueLength);
int XsdkGetSockOpt(int socketFd, int level, int option,
                   char* value, int* valueLength);
int XsdkSelect(int ignoredNfds, fd_set* readSet, fd_set* writeSet,
               fd_set* errorSet, timeval* timeout);
int XsdkIoctlSocket(int socketFd, long command, unsigned long* value);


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

#define closesocket close
#define WSAGetLastError() errno
#define WSAETIMEDOUT ETIMEDOUT
#define setsockopt XsdkSetSockOpt
#define getsockopt XsdkGetSockOpt
#define select XsdkSelect
#define ioctlsocket XsdkIoctlSocket

#ifndef _snprintf
#define _snprintf snprintf
#endif
#ifndef _vsnprintf
#define _vsnprintf vsnprintf
#endif

#ifndef FIONBIO
#define FIONBIO 0x584E
#endif
