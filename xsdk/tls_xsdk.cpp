#include "tls_xsdk.h"

#include "platform_xsdk.h"
#include <mbedtls/entropy.h>
#include <mbedtls/net_sockets.h>
#include <cerrno>
#include <cstring>
#include <sys/socket.h>
#include <poll.h>

namespace XenonNowXsdk {
namespace {
int EntropyFromSystem(void*, unsigned char* output, size_t length)
{
    return FillRandom(output, length) ? 0 : MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
}

int SocketSend(void* context, const unsigned char* buffer, size_t length)
{
    const int fd = *static_cast<int*>(context);
    for (;;) {
        const ssize_t sent = send(fd, buffer, length, 0);
        if (sent >= 0)
            return static_cast<int>(sent);
        if (errno == EINTR)
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            return MBEDTLS_ERR_SSL_WANT_WRITE;
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
}

int SocketReceive(void* context, unsigned char* buffer, size_t length)
{
    const int fd = *static_cast<int*>(context);
    for (;;) {
        const ssize_t received = recv(fd, buffer, length, 0);
        if (received >= 0)
            return static_cast<int>(received);
        if (errno == EINTR)
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            return MBEDTLS_ERR_SSL_WANT_READ;
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
}
}

void TlsClientInit(TlsClient& client)
{
    client.socketFd = -1;
    client.initialized = false;
    client.contextsReady = true;
    mbedtls_ssl_init(&client.ssl);
    mbedtls_ssl_config_init(&client.config);
    mbedtls_x509_crt_init(&client.trust);
    mbedtls_ctr_drbg_init(&client.random);
}

bool TlsClientConnect(TlsClient& client, const char* host, uint16_t port,
                      const unsigned char* caPem, size_t caPemLength,
                      int timeoutMs, int& errorCode)
{
    errorCode = 0;
    if (!host || !*host || !caPem || !caPemLength) {
        errorCode = MBEDTLS_ERR_X509_BAD_INPUT_DATA;
        return false;
    }

    client.socketFd = ConnectTcp(host, port, timeoutMs);
    if (client.socketFd < 0) {
        errorCode = MBEDTLS_ERR_NET_CONNECT_FAILED;
        return false;
    }

    static const unsigned char personalization[] = "XenonNow-XSDK-TLS";
    int result = mbedtls_ctr_drbg_seed(&client.random, EntropyFromSystem, nullptr,
                                      personalization, sizeof(personalization) - 1);
    if (result == 0)
        result = mbedtls_x509_crt_parse(&client.trust, caPem, caPemLength);
    if (result == 0)
        result = mbedtls_ssl_config_defaults(&client.config,
            MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
            MBEDTLS_SSL_PRESET_DEFAULT);
    if (result == 0) {
        mbedtls_ssl_conf_authmode(&client.config, MBEDTLS_SSL_VERIFY_REQUIRED);
        mbedtls_ssl_conf_ca_chain(&client.config, &client.trust, nullptr);
        mbedtls_ssl_conf_rng(&client.config, mbedtls_ctr_drbg_random, &client.random);
        result = mbedtls_ssl_setup(&client.ssl, &client.config);
    }
    if (result == 0)
        result = mbedtls_ssl_set_hostname(&client.ssl, host);
    if (result == 0) {
        mbedtls_ssl_set_bio(&client.ssl, &client.socketFd, SocketSend, SocketReceive, nullptr);
        const uint64_t deadline = MonotonicMilliseconds() + static_cast<uint64_t>(timeoutMs);
        for (;;) {
            result = mbedtls_ssl_handshake(&client.ssl);
            if (result != MBEDTLS_ERR_SSL_WANT_READ &&
                result != MBEDTLS_ERR_SSL_WANT_WRITE)
                break;

            const uint64_t now = MonotonicMilliseconds();
            if (now >= deadline) {
                result = MBEDTLS_ERR_SSL_TIMEOUT;
                break;
            }
            const uint64_t remaining = deadline - now;
            pollfd descriptor{};
            descriptor.fd = client.socketFd;
            descriptor.events = result == MBEDTLS_ERR_SSL_WANT_READ ? POLLIN : POLLOUT;
            int ready;
            do {
                ready = poll(&descriptor, 1, static_cast<int>(remaining));
            } while (ready < 0 && errno == EINTR);
            if (ready <= 0 ||
                (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                result = ready == 0 ? MBEDTLS_ERR_SSL_TIMEOUT : MBEDTLS_ERR_NET_RECV_FAILED;
                break;
            }
        }
    }
    if (result == 0 && mbedtls_ssl_get_verify_result(&client.ssl) != 0)
        result = MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;

    if (result != 0) {
        errorCode = result;
        TlsClientClose(client);
        return false;
    }
    client.initialized = true;
    return true;
}

int TlsClientRead(TlsClient& client, void* buffer, size_t capacity)
{
    if (!client.initialized || (!buffer && capacity))
        return MBEDTLS_ERR_SSL_BAD_INPUT_DATA;
    return mbedtls_ssl_read(&client.ssl, static_cast<unsigned char*>(buffer), capacity);
}

int TlsClientWrite(TlsClient& client, const void* data, size_t length)
{
    if (!client.initialized || (!data && length))
        return MBEDTLS_ERR_SSL_BAD_INPUT_DATA;
    return mbedtls_ssl_write(&client.ssl, static_cast<const unsigned char*>(data), length);
}

void TlsClientClose(TlsClient& client)
{
    if (client.initialized)
        mbedtls_ssl_close_notify(&client.ssl);
    client.initialized = false;
    if (client.socketFd >= 0) {
        CloseSocket(client.socketFd);
        client.socketFd = -1;
    }
    if (client.contextsReady) {
        mbedtls_ssl_free(&client.ssl);
        mbedtls_ssl_config_free(&client.config);
        mbedtls_x509_crt_free(&client.trust);
        mbedtls_ctr_drbg_free(&client.random);
        client.contextsReady = false;
    }
}

} // namespace XenonNowXsdk
