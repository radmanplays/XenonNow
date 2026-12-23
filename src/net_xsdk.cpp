#include "net_xsdk.h"

#include "ca_roots.h"
#include "../xsdk/platform_xsdk.h"
#include "../xsdk/tls_xsdk.h"

#include <mbedtls/ssl.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netdb.h>
#include <cstdlib>
#include <cctype>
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

namespace {
mbedtls_ctr_drbg_context gSharedDtlsDrbg;
bool gSharedDtlsDrbgInitialized = false;
bool gSharedDtlsDrbgReady = false;

int SharedRandom(void*, unsigned char* output, size_t length)
{
    if (!XenonNowXsdk::FillRandom(output, length))
        return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    return 0;
}

bool HasUnsafeProxyCharacter(const std::string& value)
{
    for (size_t i = 0; i < value.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(value[i]);
        if (c <= 0x20 || c == 0x7f || c == '/' || c == '\\' || c == '@')
            return true;
    }
    return false;
}
} // namespace

bool NetInit()
{
    return true;
}

struct in_addr NetLocalAddress()
{
    struct in_addr address{};
    address.s_addr = htonl(INADDR_ANY);
    struct ifaddrs* interfaces = nullptr;
    if (getifaddrs(&interfaces) != 0 || !interfaces)
        return address;

    for (struct ifaddrs* current = interfaces; current; current = current->ifa_next) {
        if (!current->ifa_addr || current->ifa_addr->sa_family != AF_INET)
            continue;
        const struct in_addr candidate =
            reinterpret_cast<const struct sockaddr_in*>(current->ifa_addr)->sin_addr;
        if (candidate.s_addr != htonl(INADDR_ANY)) {
            address = candidate;
            break;
        }
    }
    freeifaddrs(interfaces);
    return address;
}

int OpenSocket(int socketType, int protocol)
{
    return ::socket(AF_INET, socketType, protocol);
}

bool NetResolve(const std::string& host, struct in_addr& address, std::string& error)
{
    error.clear();
    if (host.empty()) {
        error = "empty host name";
        return false;
    }
    if (inet_pton(AF_INET, host.c_str(), &address) == 1)
        return true;

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* result = nullptr;
    const int status = getaddrinfo(host.c_str(), nullptr, &hints, &result);
    if (status != 0 || !result) {
        error = std::string("DNS lookup failed for ") + host + ": " +
            (status != 0 ? gai_strerror(status) : "no IPv4 address");
        if (result)
            freeaddrinfo(result);
        return false;
    }
    const sockaddr_in* resolved = reinterpret_cast<const sockaddr_in*>(result->ai_addr);
    address = resolved->sin_addr;
    freeaddrinfo(result);
    return true;
}

bool ProxyParse(const std::string& raw, Proxy& proxy, std::string& error)
{
    proxy.type = PROXY_NONE;
    proxy.host.clear();
    proxy.user.clear();
    proxy.password.clear();
    proxy.port = 0;
    error.clear();

    size_t first = raw.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return true;
    const size_t last = raw.find_last_not_of(" \t\r\n");
    std::string value = raw.substr(first, last - first + 1);
    ProxyType type = PROXY_HTTP;

    const size_t scheme = value.find("://");
    if (scheme != std::string::npos) {
        std::string name = value.substr(0, scheme);
        for (size_t i = 0; i < name.size(); ++i)
            name[i] = static_cast<char>(tolower(static_cast<unsigned char>(name[i])));
        if (name == "socks5" || name == "socks5h")
            type = PROXY_SOCKS5;
        else if (name != "http") {
            error = "unsupported proxy scheme";
            return false;
        }
        value.erase(0, scheme + 3);
    }

    while (!value.empty() && value[value.size() - 1] == '/')
        value.erase(value.size() - 1);
    const size_t at = value.rfind('@');
    if (at != std::string::npos) {
        const std::string credentials = value.substr(0, at);
        const size_t separator = credentials.find(':');
        proxy.user = credentials.substr(0, separator);
        proxy.password = separator == std::string::npos ?
            std::string() : credentials.substr(separator + 1);
        value.erase(0, at + 1);
        if (proxy.user.empty() || proxy.user.size() > 255 || proxy.password.size() > 255) {
            error = "invalid proxy credentials";
            return false;
        }
    }

    const size_t colon = value.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= value.size()) {
        error = "proxy must include host and port";
        return false;
    }
    const std::string portText = value.substr(colon + 1);
    for (size_t i = 0; i < portText.size(); ++i) {
        if (portText[i] < '0' || portText[i] > '9') {
            error = "invalid proxy port";
            return false;
        }
    }
    char* end = nullptr;
    const long port = strtol(portText.c_str(), &end, 10);
    if (!end || *end || port < 1 || port > 65535) {
        error = "proxy port is out of range";
        return false;
    }
    const std::string host = value.substr(0, colon);
    if (host.size() > 253 || host.find_first_of("[]") != std::string::npos ||
        HasUnsafeProxyCharacter(host)) {
        error = "invalid proxy host";
        return false;
    }
    proxy.type = type;
    proxy.host = host;
    proxy.port = static_cast<int>(port);
    return true;
}

bool TlsInit()
{
    if (gSharedDtlsDrbgReady)
        return true;
    if (!gSharedDtlsDrbgInitialized) {
        mbedtls_ctr_drbg_init(&gSharedDtlsDrbg);
        gSharedDtlsDrbgInitialized = true;
    }
    static const unsigned char personalization[] = "XenonNow DTLS";
    const int result = mbedtls_ctr_drbg_seed(&gSharedDtlsDrbg, SharedRandom,
        nullptr, personalization, sizeof(personalization));
    if (result != 0) {
        mbedtls_ctr_drbg_free(&gSharedDtlsDrbg);
        gSharedDtlsDrbgInitialized = false;
        return false;
    }
    gSharedDtlsDrbgReady = true;
    return true;
}

void* TlsRandomContext()
{
    return TlsInit() ? static_cast<void*>(&gSharedDtlsDrbg) : nullptr;
}

std::string TlsError(int errorCode)
{
    char buffer[128];
    mbedtls_strerror(errorCode, buffer, sizeof(buffer));
    return std::string(buffer);
}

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
