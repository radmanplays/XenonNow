#include "net_xsdk.h"

#include "ca_roots.h"
#include "../xsdk/platform_xsdk.h"
#include "../xsdk/tls_xsdk.h"

#include <mbedtls/ssl.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <new>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>

namespace {
void AppendBase64(std::string& output, const unsigned char* data, size_t length)
{
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t column = 0;
    for (size_t i = 0; i < length; i += 3) {
        const unsigned int a = data[i];
        const unsigned int b = i + 1 < length ? data[i + 1] : 0;
        const unsigned int c = i + 2 < length ? data[i + 2] : 0;
        const unsigned int value = (a << 16) | (b << 8) | c;
        const char quartet[4] = {
            alphabet[(value >> 18) & 63],
            alphabet[(value >> 12) & 63],
            i + 1 < length ? alphabet[(value >> 6) & 63] : '=',
            i + 2 < length ? alphabet[value & 63] : '='
        };
        for (size_t j = 0; j < 4; ++j) {
            output += quartet[j];
            if (++column == 64) {
                output += '\n';
                column = 0;
            }
        }
    }
    if (column)
        output += '\n';
}

std::string BuildCaBundle()
{
    std::string pem;
    for (size_t i = 0; i < sizeof(caRoots) / sizeof(caRoots[0]); ++i) {
        pem += "-----BEGIN CERTIFICATE-----\n";
        AppendBase64(pem, caRoots[i].der, caRoots[i].length);
        pem += "-----END CERTIFICATE-----\n";
    }
    return pem;
}

const std::string& CaBundlePem()
{
    static const std::string bundle = BuildCaBundle();
    return bundle;
}

bool WaitForSocket(int fd, short events, unsigned int timeoutMs)
{
    if (fd < 0)
        return false;
    pollfd descriptor{};
    descriptor.fd = fd;
    descriptor.events = events;
    const int timeout = timeoutMs ? static_cast<int>(timeoutMs) : -1;
    int result;
    do {
        result = poll(&descriptor, 1, timeout);
    } while (result < 0 && errno == EINTR);
    return result > 0 && (descriptor.revents & (events | POLLERR | POLLHUP)) != 0;
}
} // namespace

struct TlsConnection {
    XenonNowXsdk::TlsClient client;
    unsigned int timeoutMs;
};

TlsConnection* TlsConnect(const std::string& host, int port,
                          std::string& error, const Proxy* proxy)
{
    error.clear();
    if (host.empty() || port < 1 || port > 65535) {
        error = "invalid TLS destination";
        return nullptr;
    }
    if (proxy && proxy->type != PROXY_NONE) {
        error = "proxy transport is not yet ported to XSDK";
        return nullptr;
    }

    TlsConnection* connection = new (std::nothrow) TlsConnection{};
    if (!connection) {
        error = "not enough memory for TLS connection";
        return nullptr;
    }
    XenonNowXsdk::TlsClientInit(connection->client);
    connection->timeoutMs = 15000;

    const std::string& caPem = CaBundlePem();
    int tlsError = 0;
    if (!XenonNowXsdk::TlsClientConnect(connection->client, host.c_str(),
            static_cast<uint16_t>(port),
            reinterpret_cast<const unsigned char*>(caPem.c_str()),
            caPem.size() + 1, static_cast<int>(connection->timeoutMs), tlsError)) {
        char errorText[96];
        std::snprintf(errorText, sizeof(errorText), "TLS connection failed (mbedTLS %d)", tlsError);
        error = errorText;
        XenonNowXsdk::TlsClientClose(connection->client);
        delete connection;
        return nullptr;
    }
    return connection;
}

bool TlsWrite(TlsConnection* connection, const void* data, size_t length)
{
    if (!connection || (!data && length))
        return false;
    const unsigned char* bytes = static_cast<const unsigned char*>(data);
    size_t offset = 0;
    while (offset < length) {
        const int result = XenonNowXsdk::TlsClientWrite(
            connection->client, bytes + offset, length - offset);
        if (result > 0) {
            offset += static_cast<size_t>(result);
            continue;
        }
        if (result == MBEDTLS_ERR_SSL_WANT_READ) {
            if (WaitForSocket(connection->client.socketFd, POLLIN, connection->timeoutMs))
                continue;
        } else if (result == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (WaitForSocket(connection->client.socketFd, POLLOUT, connection->timeoutMs))
                continue;
        }
        return false;
    }
    return true;
}

int TlsRead(TlsConnection* connection, void* buffer, size_t length)
{
    if (!connection || (!buffer && length))
        return -1;
    const int result = XenonNowXsdk::TlsClientRead(connection->client, buffer, length);
    if (result >= 0)
        return result;
    if (result == MBEDTLS_ERR_SSL_WANT_READ || result == MBEDTLS_ERR_SSL_WANT_WRITE)
        return -2;
    return -1;
}

void TlsSetTimeout(TlsConnection* connection, unsigned int milliseconds)
{
    if (!connection || connection->client.socketFd < 0)
        return;
    connection->timeoutMs = milliseconds;
    timeval timeout{};
    timeout.tv_sec = milliseconds / 1000;
    timeout.tv_usec = static_cast<suseconds_t>(milliseconds % 1000) * 1000;
    setsockopt(connection->client.socketFd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(connection->client.socketFd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
}

bool TlsReadable(TlsConnection* connection)
{
    if (!connection || !connection->client.initialized)
        return false;
    if (mbedtls_ssl_check_pending(&connection->client.ssl))
        return true;
    pollfd descriptor{};
    descriptor.fd = connection->client.socketFd;
    descriptor.events = POLLIN;
    int result;
    do {
        result = poll(&descriptor, 1, 0);
    } while (result < 0 && errno == EINTR);
    return result > 0 && (descriptor.revents & (POLLIN | POLLERR | POLLHUP)) != 0;
}

void TlsClose(TlsConnection* connection)
{
    if (!connection)
        return;
    XenonNowXsdk::TlsClientClose(connection->client);
    delete connection;
}
