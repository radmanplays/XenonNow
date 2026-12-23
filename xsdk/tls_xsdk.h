#pragma once

#include <cstddef>
#include <cstdint>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ssl.h>
#include <mbedtls/ssl_ciphersuites.h>
#include <mbedtls/x509_crt.h>

namespace XenonNowXsdk {
struct TlsClient {
    int socketFd;
    bool initialized;
    bool contextsReady;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config config;
    mbedtls_x509_crt trust;
    mbedtls_ctr_drbg_context random;
};

void TlsClientInit(TlsClient& client);
bool TlsClientConnect(TlsClient& client, const char* host, uint16_t port,
                      const unsigned char* caPem, size_t caPemLength,
                      int timeoutMs, int& errorCode);
int TlsClientRead(TlsClient& client, void* buffer, size_t capacity);
int TlsClientWrite(TlsClient& client, const void* data, size_t length);
void TlsClientClose(TlsClient& client);
}
