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
#include <pthread.h>
#include "xsdk/kernel.h"

typedef int SOCKET;
typedef uint32_t DWORD;
typedef int32_t LONG;
typedef uint16_t WORD;
typedef int16_t SHORT;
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

// XInput-compatible Xbox 360 gamepad button masks used by the shared overlay/input code.
#ifndef XINPUT_GAMEPAD_DPAD_UP
#define XINPUT_GAMEPAD_DPAD_UP          0x0001
#define XINPUT_GAMEPAD_DPAD_DOWN        0x0002
#define XINPUT_GAMEPAD_DPAD_LEFT        0x0004
#define XINPUT_GAMEPAD_DPAD_RIGHT       0x0008
#define XINPUT_GAMEPAD_START            0x0010
#define XINPUT_GAMEPAD_BACK             0x0020
#define XINPUT_GAMEPAD_LEFT_THUMB       0x0040
#define XINPUT_GAMEPAD_RIGHT_THUMB      0x0080
#define XINPUT_GAMEPAD_LEFT_SHOULDER    0x0100
#define XINPUT_GAMEPAD_RIGHT_SHOULDER   0x0200
#define XINPUT_GAMEPAD_A                0x1000
#define XINPUT_GAMEPAD_B                0x2000
#define XINPUT_GAMEPAD_X                0x4000
#define XINPUT_GAMEPAD_Y                0x8000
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

struct XINPUT_STATE {
    DWORD dwPacketNumber;
    XINPUT_GAMEPAD Gamepad;
};
typedef void* LPVOID;
typedef DWORD (*LPTHREAD_START_ROUTINE)(LPVOID);
typedef pthread_mutex_t CRITICAL_SECTION;
#ifndef WINAPI
#define WINAPI
#endif
#ifndef CREATE_SUSPENDED
#define CREATE_SUSPENDED 0x00000004
#endif
#ifndef INFINITE
#define INFINITE 0xFFFFFFFFU
#endif
#ifndef WAIT_OBJECT_0
#define WAIT_OBJECT_0 0
#endif
#ifndef WAIT_TIMEOUT
#define WAIT_TIMEOUT 258
#endif
#ifndef ERROR_DEVICE_NOT_CONNECTED
#define ERROR_DEVICE_NOT_CONNECTED 1167
#endif
#ifndef XUSER_MAX_COUNT
#define XUSER_MAX_COUNT 4
#endif


HANDLE CreateThread(void* attributes, size_t stackSize, LPTHREAD_START_ROUTINE start,
                    LPVOID context, DWORD flags, DWORD* threadId);
DWORD ResumeThread(HANDLE thread);
DWORD WaitForSingleObject(HANDLE handle, DWORD milliseconds);
BOOL CloseHandle(HANDLE handle);
void XSetThreadProcessor(HANDLE thread, int processor);
void InitializeCriticalSection(CRITICAL_SECTION* section);
void DeleteCriticalSection(CRITICAL_SECTION* section);
void EnterCriticalSection(CRITICAL_SECTION* section);
void LeaveCriticalSection(CRITICAL_SECTION* section);
LONG InterlockedIncrement(volatile LONG* value);
DWORD XInputGetState(DWORD userIndex, XINPUT_STATE* state);
HANDLE CreateEvent(void* attributes, BOOL manualReset, BOOL initialState, const char* name);
BOOL SetEvent(HANDLE event);
BOOL SetThreadPriority(HANDLE thread, int priority);
#ifndef THREAD_PRIORITY_ABOVE_NORMAL
#define THREAD_PRIORITY_ABOVE_NORMAL 1
#endif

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

extern volatile bool g_quitRequested;
extern volatile bool g_streaming;
extern volatile bool g_relaunch;
extern volatile bool g_leaveRunning;
