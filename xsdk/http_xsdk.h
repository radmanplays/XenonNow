#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace XenonNowXsdk {

struct HttpResponse {
    int status;
    std::string body;
    std::string location;
};

typedef void (*HttpProgress)(size_t received);

// Executes one HTTPS/1.1 request on a fresh TLS connection. The caller supplies
// a PEM CA bundle; certificate and hostname verification are mandatory.
bool HttpRequest(const char* method, const std::string& url,
                 const std::vector<std::string>& headers,
                 const std::string& body, const char* contentType,
                 const unsigned char* caPem, size_t caPemLength,
                 int timeoutMs, HttpResponse& response, std::string& error,
                 HttpProgress progress = nullptr);

bool SplitHttpsUrl(const std::string& url, std::string& host,
                   uint16_t& port, std::string& path);
std::string UrlEncode(const std::string& text);

} // namespace XenonNowXsdk
