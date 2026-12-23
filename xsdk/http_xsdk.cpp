#include "http_xsdk.h"
#include "http_protocol.h"

#include "tls_xsdk.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace XenonNowXsdk {
namespace {
const size_t kMaxReply = 32U * 1024U * 1024U;

std::string Lower(const std::string& value)
{
    std::string result = value;
    for (size_t i = 0; i < result.size(); ++i) {
        if (result[i] >= 'A' && result[i] <= 'Z')
            result[i] = static_cast<char>(result[i] - 'A' + 'a');
    }
    return result;
}

bool IsTokenChar(unsigned char c)
{
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
        (c >= 'a' && c <= 'z'))
        return true;
    return std::strchr("!#$%&'*+-.^_`|~", c) != nullptr;
}

bool IsValidHost(const std::string& host)
{
    if (host.empty() || host.size() > 253)
        return false;
    size_t labelStart = 0;
    for (size_t i = 0; i <= host.size(); ++i) {
        if (i != host.size() && host[i] != '.')
            continue;
        const size_t labelLength = i - labelStart;
        if (labelLength == 0 || labelLength > 63 ||
            host[labelStart] == '-' || host[i - 1] == '-')
            return false;
        for (size_t j = labelStart; j < i; ++j) {
            const unsigned char ch = static_cast<unsigned char>(host[j]);
            if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                  (ch >= '0' && ch <= '9') || ch == '-'))
                return false;
        }
        labelStart = i + 1;
    }
    return true;
}

bool WriteAll(TlsClient& client, const std::string& data)
{
    size_t sent = 0;
    while (sent < data.size()) {
        const int count = TlsClientWrite(client, data.data() + sent, data.size() - sent);
        if (count <= 0)
            return false;
        sent += static_cast<size_t>(count);
    }
    return true;
}
}

bool SplitHttpsUrl(const std::string& url, std::string& host,
                   uint16_t& port, std::string& path)
{
    const std::string prefix = "https://";
    if (url.compare(0, prefix.size(), prefix) != 0)
        return false;
    const size_t start = prefix.size();
    const size_t pathStart = url.find_first_of("/?#", start);
    const std::string authority = url.substr(start, pathStart == std::string::npos
        ? std::string::npos : pathStart - start);
    if (authority.empty() || authority.find('@') != std::string::npos ||
        authority.find('[') != std::string::npos)
        return false;
    const size_t colon = authority.rfind(':');
    host = colon == std::string::npos ? authority : authority.substr(0, colon);
    if (!IsValidHost(host))
        return false;
    unsigned long parsedPort = 443;
    if (colon != std::string::npos) {
        char* end = nullptr;
        parsedPort = std::strtoul(authority.c_str() + colon + 1, &end, 10);
        if (!end || *end != 0 || parsedPort == 0 || parsedPort > 65535)
            return false;
    }
    if (host.empty())
        return false;
    port = static_cast<uint16_t>(parsedPort);
    path = pathStart == std::string::npos ? "/" : url.substr(pathStart);
    const size_t fragment = path.find('#');
    if (fragment != std::string::npos)
        path.resize(fragment);
    if (path.empty())
        path = "/";
    else if (path[0] == '?')
        path.insert(path.begin(), '/');
    for (size_t i = 0; i < path.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(path[i]);
        if (ch <= 0x20 || ch == 0x7f)
            return false;
    }
    return true;
}

std::string UrlEncode(const std::string& text)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string encoded;
    for (size_t i = 0; i < text.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || std::strchr("-_.~", c)) {
            encoded += static_cast<char>(c);
        } else {
            encoded += '%';
            encoded += hex[c >> 4];
            encoded += hex[c & 15];
        }
    }
    return encoded;
}

bool HttpRequest(const char* method, const std::string& url,
                 const std::vector<std::string>& headers,
                 const std::string& body, const char* contentType,
                 const unsigned char* caPem, size_t caPemLength,
                 int timeoutMs, HttpResponse& response, std::string& error,
                 HttpProgress progress)
{
    response.status = 0;
    response.body.clear();
    response.location.clear();
    error.clear();
    if (!method || !*method || !caPem || !caPemLength || timeoutMs <= 0) {
        error = "invalid HTTPS request arguments";
        return false;
    }
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(method); *p; ++p) {
        if (!IsTokenChar(*p)) {
            error = "invalid HTTP method";
            return false;
        }
    }

    std::string host, path;
    uint16_t port = 443;
    if (!SplitHttpsUrl(url, host, port, path)) {
        error = "unsupported or invalid HTTPS URL";
        return false;
    }

    TlsClient client;
    TlsClientInit(client);
    int tlsError = 0;
    if (!TlsClientConnect(client, host.c_str(), port, caPem, caPemLength,
                          timeoutMs, tlsError)) {
        char message[96];
        std::snprintf(message, sizeof(message), "TLS connection failed (%d)", tlsError);
        error = message;
        return false;
    }

    std::string request = std::string(method) + " " + path + " HTTP/1.1\r\nHost: " +
        host + "\r\nConnection: close\r\n";
    for (size_t i = 0; i < headers.size(); ++i) {
        const size_t colon = headers[i].find(':');
        if (colon == std::string::npos || colon == 0) {
            error = "invalid HTTP header";
            TlsClientClose(client);
            return false;
        }
        for (size_t j = 0; j < colon; ++j) {
            if (!IsTokenChar(static_cast<unsigned char>(headers[i][j]))) {
                error = "invalid HTTP header name";
                TlsClientClose(client);
                return false;
            }
        }
        const std::string name = Lower(headers[i].substr(0, colon));
        if (name == "host" || name == "content-length" ||
            name == "transfer-encoding" || name == "connection") {
            error = "caller may not override a managed HTTP header";
            TlsClientClose(client);
            return false;
        }
        for (size_t j = colon + 1; j < headers[i].size(); ++j) {
            const unsigned char ch = static_cast<unsigned char>(headers[i][j]);
            if ((ch < 0x20 && ch != '\t') || ch == 0x7f) {
                error = "invalid HTTP header value";
                TlsClientClose(client);
                return false;
            }
        }
        request += headers[i] + "\r\n";
    }
    if (contentType) {
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(contentType); *p; ++p) {
            if ((*p < 0x20 && *p != '\t') || *p == 0x7f) {
                error = "invalid HTTP content type";
                TlsClientClose(client);
                return false;
            }
        }
    }
    if (!body.empty() || std::strcmp(method, "POST") == 0 ||
        std::strcmp(method, "PUT") == 0) {
        request += "Content-Length: " + std::to_string(body.size()) + "\r\n";
        if (contentType)
            request += std::string("Content-Type: ") + contentType + "\r\n";
    }
    request += "\r\n";
    request += body;

    if (!WriteAll(client, request)) {
        error = "failed to send HTTPS request";
        TlsClientClose(client);
        return false;
    }

    std::string raw;
    char buffer[4096];
    for (;;) {
        const int count = TlsClientRead(client, buffer, sizeof(buffer));
        if (count == 0)
            break;
        if (count < 0) {
            error = "HTTPS response read failed";
            TlsClientClose(client);
            return false;
        }
        if (static_cast<size_t>(count) > kMaxReply - raw.size()) {
            error = "HTTPS response exceeds the 32 MiB limit";
            TlsClientClose(client);
            return false;
        }
        raw.append(buffer, static_cast<size_t>(count));
        if (progress)
            progress(raw.size());
    }
    TlsClientClose(client);

    return ParseHttpResponse(method, raw, response, error);
}

} // namespace XenonNowXsdk
