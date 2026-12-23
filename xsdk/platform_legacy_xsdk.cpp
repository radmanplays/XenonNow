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
#include <sys/socket.h>
#include <poll.h>
#include <time.h>
#include <new>
#include <sys/time.h>
#include <fcntl.h>


static const uint32_t XSDK_THREAD_MAGIC = 0x58544844U;
static const uint32_t XSDK_EVENT_MAGIC = 0x58455654U;

struct XsdkThreadHandle {
    uint32_t magic;
    pthread_t native;
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    LPTHREAD_START_ROUTINE start;
    LPVOID context;
    bool released;
    bool completed;
    bool autoFree;
};

namespace {
void DestroyThreadHandle(XsdkThreadHandle* handle)
{
    pthread_cond_destroy(&handle->condition);
    pthread_mutex_destroy(&handle->mutex);
    delete handle;
}

void* XsdkThreadMain(void* opaque)
{
    XsdkThreadHandle* handle = static_cast<XsdkThreadHandle*>(opaque);
    pthread_mutex_lock(&handle->mutex);
    while (!handle->released)
        pthread_cond_wait(&handle->condition, &handle->mutex);
    pthread_mutex_unlock(&handle->mutex);

    handle->start(handle->context);

    pthread_mutex_lock(&handle->mutex);
    handle->completed = true;
    const bool release = handle->autoFree;
    pthread_cond_broadcast(&handle->condition);
    pthread_mutex_unlock(&handle->mutex);
    if (release)
        DestroyThreadHandle(handle);
    return nullptr;
}

void DeadlineFromNow(DWORD milliseconds, timespec& deadline)
{
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += milliseconds / 1000;
    deadline.tv_nsec += static_cast<long>(milliseconds % 1000) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        ++deadline.tv_sec;
        deadline.tv_nsec -= 1000000000L;
    }
}
} // namespace

HANDLE CreateThread(void*, size_t stackSize, LPTHREAD_START_ROUTINE start,
                    LPVOID context, DWORD flags, DWORD*)
{
    if (!start)
        return 0;
    XsdkThreadHandle* handle = new (std::nothrow) XsdkThreadHandle{};
    if (!handle)
        return 0;
    if (pthread_mutex_init(&handle->mutex, nullptr) != 0) {
        delete handle;
        return 0;
    }
    if (pthread_cond_init(&handle->condition, nullptr) != 0) {
        pthread_mutex_destroy(&handle->mutex);
        delete handle;
        return 0;
    }
    handle->magic = XSDK_THREAD_MAGIC;
    handle->start = start;
    handle->context = context;
    handle->released = (flags & CREATE_SUSPENDED) == 0;
    handle->completed = false;
    handle->autoFree = false;

    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    if (stackSize >= 16384U)
        pthread_attr_setstacksize(&attributes, stackSize);
    const int result = pthread_create(&handle->native, &attributes, XsdkThreadMain, handle);
    pthread_attr_destroy(&attributes);
    if (result != 0) {
        DestroyThreadHandle(handle);
        return 0;
    }
    return static_cast<HANDLE>(reinterpret_cast<uintptr_t>(handle));
}

struct XsdkEventHandle {
    uint32_t magic;
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    bool manualReset;
    bool signaled;
};

static void* XsdkPointerFromHandle(HANDLE value)
{
    return reinterpret_cast<void*>(static_cast<uintptr_t>(value));
}
static XsdkThreadHandle* XsdkThreadFromHandle(HANDLE value)
{
    return static_cast<XsdkThreadHandle*>(XsdkPointerFromHandle(value));
}
static XsdkEventHandle* XsdkEventFromHandle(HANDLE value)
{
    return static_cast<XsdkEventHandle*>(XsdkPointerFromHandle(value));
}

HANDLE CreateEvent(void*, BOOL manualReset, BOOL initialState, const char*)
{
    XsdkEventHandle* event = new (std::nothrow) XsdkEventHandle{};
    if (!event)
        return 0;
    if (pthread_mutex_init(&event->mutex, nullptr) != 0) {
        delete event;
        return 0;
    }
    if (pthread_cond_init(&event->condition, nullptr) != 0) {
        pthread_mutex_destroy(&event->mutex);
        delete event;
        return 0;
    }
    event->magic = XSDK_EVENT_MAGIC;
    event->manualReset = manualReset != 0;
    event->signaled = initialState != 0;
    return static_cast<HANDLE>(reinterpret_cast<uintptr_t>(event));
}

BOOL SetEvent(HANDLE value)
{
    XsdkEventHandle* event = XsdkEventFromHandle(value);
    if (!event || event->magic != XSDK_EVENT_MAGIC)
        return FALSE;
    pthread_mutex_lock(&event->mutex);
    event->signaled = true;
    if (event->manualReset)
        pthread_cond_broadcast(&event->condition);
    else
        pthread_cond_signal(&event->condition);
    pthread_mutex_unlock(&event->mutex);
    return TRUE;
}

BOOL SetThreadPriority(HANDLE, int)
{
    // XSDK's pthread backend has no Windows priority mapping.
    return TRUE;
}

DWORD ResumeThread(HANDLE value)
{
    XsdkThreadHandle* handle = XsdkThreadFromHandle(value);
    if (!handle)
        return static_cast<DWORD>(-1);
    pthread_mutex_lock(&handle->mutex);
    const bool wasSuspended = !handle->released;
    handle->released = true;
    pthread_cond_broadcast(&handle->condition);
    pthread_mutex_unlock(&handle->mutex);
    return wasSuspended ? 1U : 0U;
}

DWORD WaitForSingleObject(HANDLE value, DWORD milliseconds)
{
    void* opaque = XsdkPointerFromHandle(value);
    if (!opaque)
        return WAIT_TIMEOUT;
    const uint32_t magic = *static_cast<const uint32_t*>(opaque);
    if (magic == XSDK_EVENT_MAGIC) {
        XsdkEventHandle* event = XsdkEventFromHandle(value);
        pthread_mutex_lock(&event->mutex);
        int result = 0;
        if (milliseconds == INFINITE) {
            while (!event->signaled && result == 0)
                result = pthread_cond_wait(&event->condition, &event->mutex);
        } else {
            timespec deadline{};
            DeadlineFromNow(milliseconds, deadline);
            while (!event->signaled && result == 0)
                result = pthread_cond_timedwait(&event->condition, &event->mutex, &deadline);
        }
        const bool signaled = event->signaled;
        if (signaled && !event->manualReset)
            event->signaled = false;
        pthread_mutex_unlock(&event->mutex);
        return signaled ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
    }
    XsdkThreadHandle* handle = XsdkThreadFromHandle(value);
    if (handle->magic != XSDK_THREAD_MAGIC)
        return WAIT_TIMEOUT;
    pthread_mutex_lock(&handle->mutex);
    int result = 0;
    if (milliseconds == INFINITE) {
        while (!handle->completed && result == 0)
            result = pthread_cond_wait(&handle->condition, &handle->mutex);
    } else {
        timespec deadline{};
        DeadlineFromNow(milliseconds, deadline);
        while (!handle->completed && result == 0)
            result = pthread_cond_timedwait(&handle->condition, &handle->mutex, &deadline);
    }
    const bool completed = handle->completed;
    pthread_mutex_unlock(&handle->mutex);
    if (completed)
        return WAIT_OBJECT_0;
    (void)result;
    return WAIT_TIMEOUT;
}

BOOL CloseHandle(HANDLE value)
{
    void* opaque = XsdkPointerFromHandle(value);
    if (!opaque)
        return FALSE;
    const uint32_t magic = *static_cast<const uint32_t*>(opaque);
    if (magic == XSDK_EVENT_MAGIC) {
        XsdkEventHandle* event = XsdkEventFromHandle(value);
        pthread_cond_destroy(&event->condition);
        pthread_mutex_destroy(&event->mutex);
        event->magic = 0;
        delete event;
        return TRUE;
    }
    XsdkThreadHandle* handle = XsdkThreadFromHandle(value);
    if (handle->magic != XSDK_THREAD_MAGIC)
        return FALSE;
    pthread_mutex_lock(&handle->mutex);
    if (handle->completed) {
        pthread_mutex_unlock(&handle->mutex);
        pthread_join(handle->native, nullptr);
        DestroyThreadHandle(handle);
    } else {
        handle->autoFree = true;
        pthread_mutex_unlock(&handle->mutex);
        pthread_detach(handle->native);
    }
    return TRUE;
}

void XSetThreadProcessor(HANDLE, int)
{
    // XSDK exposes no affinity API for the POSIX thread backend.
}

void InitializeCriticalSection(CRITICAL_SECTION* section)
{
    if (section)
        pthread_mutex_init(section, nullptr);
}

void DeleteCriticalSection(CRITICAL_SECTION* section)
{
    if (section)
        pthread_mutex_destroy(section);
}

void EnterCriticalSection(CRITICAL_SECTION* section)
{
    if (section)
        pthread_mutex_lock(section);
}

void LeaveCriticalSection(CRITICAL_SECTION* section)
{
    if (section)
        pthread_mutex_unlock(section);
}

LONG InterlockedIncrement(volatile LONG* value)
{
    return value ? __sync_add_and_fetch(value, 1) : 0;
}

DWORD XInputGetState(DWORD userIndex, XINPUT_STATE* state)
{
    if (!state)
        return ERROR_DEVICE_NOT_CONNECTED;
    XenonNowXsdk::ControllerState controller{};
    if (!XenonNowXsdk::PollController(userIndex, controller))
        return ERROR_DEVICE_NOT_CONNECTED;
    state->dwPacketNumber = controller.packetNumber;
    state->Gamepad.wButtons = controller.buttons;
    state->Gamepad.bLeftTrigger = controller.leftTrigger;
    state->Gamepad.bRightTrigger = controller.rightTrigger;
    state->Gamepad.sThumbLX = controller.leftX;
    state->Gamepad.sThumbLY = controller.leftY;
    state->Gamepad.sThumbRX = controller.rightX;
    state->Gamepad.sThumbRY = controller.rightY;
    return ERROR_SUCCESS;
}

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
    pollfd descriptors[FD_SETSIZE];
    nfds_t count = 0;
    for (int fd = 0; fd < FD_SETSIZE; ++fd) {
        short events = 0;
        if (readSet && FD_ISSET(fd, readSet))
            events |= POLLIN;
        if (writeSet && FD_ISSET(fd, writeSet))
            events |= POLLOUT;
        if (errorSet && FD_ISSET(fd, errorSet))
            events |= POLLERR;
        if (events) {
            descriptors[count].fd = fd;
            descriptors[count].events = events;
            descriptors[count].revents = 0;
            ++count;
        }
    }

    int timeoutMs = -1;
    if (timeout) {
        const int64_t totalUs =
            static_cast<int64_t>(timeout->tv_sec) * 1000000LL + timeout->tv_usec;
        timeoutMs = totalUs <= 0 ? 0 :
            static_cast<int>((totalUs + 999) / 1000);
    }
    int result;
    do {
        result = poll(descriptors, count, timeoutMs);
    } while (result < 0 && errno == EINTR);

    if (readSet) FD_ZERO(readSet);
    if (writeSet) FD_ZERO(writeSet);
    if (errorSet) FD_ZERO(errorSet);
    if (result <= 0)
        return result;

    int ready = 0;
    for (nfds_t i = 0; i < count; ++i) {
        const short events = descriptors[i].revents;
        bool marked = false;
        if (readSet && (events & (POLLIN | POLLHUP)))
            FD_SET(descriptors[i].fd, readSet), marked = true;
        if (writeSet && (events & POLLOUT))
            FD_SET(descriptors[i].fd, writeSet), marked = true;
        if (errorSet && (events & (POLLERR | POLLNVAL)))
            FD_SET(descriptors[i].fd, errorSet), marked = true;
        if (marked)
            ++ready;
    }
    return ready;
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
    return -1;
}


extern "C" {
volatile long gfn_pthread_next = 0;
int ff_gfn_use_vmx = 0;
int ptw32_processInitialize(void) { return 0; }
int ff_h264qpel_vmx_selftest(void) { return 0; }
int ff_h264chroma_vmx_selftest(void) { return 0; }
int ff_h264deblock_vmx_selftest(void) { return 0; }
int ff_h264idct_vmx_selftest(void) { return 0; }
}

volatile bool g_quitRequested = false;
volatile bool g_streaming = false;
volatile bool g_relaunch = false;
volatile bool g_leaveRunning = false;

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
