// Compatibility bridge for the legacy src/http.h API.
// The old XDK transport is not compiled by the XSDK target; this file keeps
// the application-facing contract while routing direct HTTPS through the
// validated XSDK TLS/HTTP implementation.
#include "../src/ca_roots.h"
#include "../src/http.h"
#include "http_xsdk.h"
#include "platform_xsdk.h"

#include <pthread.h>
#include <string>

namespace {
pthread_once_t gHttpOnce = PTHREAD_ONCE_INIT;
XenonNowXsdk::Mutex gHttpMutex{};
bool gProxyEnabled = false;

void InitializeHttpState()
{
    XenonNowXsdk::InitializeMutex(gHttpMutex);
}

class ScopedHttpLock {
public:
    ScopedHttpLock() { XenonNowXsdk::LockMutex(gHttpMutex); }
    ~ScopedHttpLock() { XenonNowXsdk::UnlockMutex(gHttpMutex); }
    ScopedHttpLock(const ScopedHttpLock&) = delete;
    ScopedHttpLock& operator=(const ScopedHttpLock&) = delete;
};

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
} // namespace

void HttpInit()
{
    pthread_once(&gHttpOnce, InitializeHttpState);
}

void HttpLock()
{
    HttpInit();
    XenonNowXsdk::LockMutex(gHttpMutex);
}

void HttpUnlock()
{
    XenonNowXsdk::UnlockMutex(gHttpMutex);
}

bool HttpSetProxy(const std::string& text, std::string& error)
{
    HttpInit();
    ScopedHttpLock lock;
    if (!text.empty()) {
        gProxyEnabled = true;
        error = "API proxy transport is not yet ported to XSDK; request was not sent";
        return false;
    }
    gProxyEnabled = false;
    error.clear();
    return true;
}

bool HttpRequest(const char* method, const std::string& url,
                 const std::vector<std::string>& headers,
                 const std::string& body, const char* contentType,
                 HttpResponse& response, std::string& error,
                 HttpProgress progress)
{
    HttpInit();
    ScopedHttpLock lock;
    response.status = 0;
    response.body.clear();
    response.location.clear();
    error.clear();

    if (gProxyEnabled) {
        error = "API proxy is configured but its transport is not yet available on XSDK";
        return false;
    }

    const std::string& caPem = CaBundlePem();
    XenonNowXsdk::HttpResponse adapted{};
    const bool ok = XenonNowXsdk::HttpRequest(
        method, url, headers, body, contentType,
        reinterpret_cast<const unsigned char*>(caPem.c_str()),
        caPem.size() + 1, 15000, adapted, error, progress);
    if (!ok)
        return false;

    response.status = adapted.status;
    response.body.swap(adapted.body);
    response.location.swap(adapted.location);
    return true;
}

bool SplitUrl(const std::string& url, std::string& host, int& port, std::string& path)
{
    std::string normalized = url;
    if (normalized.compare(0, 6, "wss://") == 0)
        normalized.replace(0, 6, "https://");
    uint16_t parsedPort = 0;
    if (!XenonNowXsdk::SplitHttpsUrl(normalized, host, parsedPort, path))
        return false;
    port = static_cast<int>(parsedPort);
    return true;
}

std::string UrlEncode(const std::string& text)
{
    return XenonNowXsdk::UrlEncode(text);
}
