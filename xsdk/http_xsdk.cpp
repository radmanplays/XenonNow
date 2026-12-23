#include "http_xsdk.h"

#include "tls_xsdk.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace XenonNowXsdk {
namespace {
const size_t kMaxReply = 32U * 1024U * 1024U;

std::string Lower(std::string value)
{
    for (size_t i = 0; i < value.size(); ++i)
        value[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(value[i])));
    return value;
}

bool Dechunk(const std::string& input, std::string& output)
{
    size_t cursor = 0;
    output.clear();
    for (;;) {
        const size_t lineEnd = input.find("\r\n", cursor);
        if (lineEnd == std::string::npos)
            return false;
        const std::string sizeText = input.substr(cursor, lineEnd - cursor);
        char* end = nullptr;
        const unsigned long chunkSize = std::strtoul(sizeText.c_str(), &end, 16);
        if (end == sizeText.c_str() || (*end != 0 && *end != ';'))
            return false;
        cursor = lineEnd + 2;
        if (chunkSize == 0) {
            const size_t trailerEnd = input.find("\r\n\r\n", cursor);
            return trailerEnd != std::string::npos ||
                   (input.size() >= cursor + 2 && input.compare(cursor, 2, "\r\n") == 0);
        }
        if (chunkSize > input.size() - cursor ||
            input.size() - cursor - static_cast<size_t>(chunkSize) < 2)
            return false;
        output.append(input, cursor, static_cast<size_t>(chunkSize));
        cursor += static_cast<size_t>(chunkSize);
        if (input.compare(cursor, 2, "\r\n") != 0)
            return false;
        cursor += 2;
    }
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
    if (!path.empty() && path[0] == '?')
        path.insert(path.begin(), '/');
    if (!path.empty() && path[0] == '#')
        path = "/";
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
    if (!method || !*method || !caPem || !caPemLength) {
        error = "invalid HTTPS request arguments";
        return false;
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
        if (headers[i].find('\r') != std::string::npos ||
            headers[i].find('\n') != std::string::npos) {
            error = "invalid HTTP header";
            TlsClientClose(client);
            return false;
        }
        request += headers[i] + "\r\n";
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

    const size_t headerEnd = raw.find("\r\n\r\n");
    if (headerEnd == std::string::npos || raw.compare(0, 5, "HTTP/") != 0) {
        error = "server returned an invalid HTTP response";
        return false;
    }
    const size_t statusSpace = raw.find(' ');
    if (statusSpace == std::string::npos || statusSpace >= headerEnd) {
        error = "server returned an invalid HTTP status line";
        return false;
    }
    response.status = std::atoi(raw.c_str() + statusSpace + 1);
    const std::string originalHeaders = raw.substr(0, headerEnd);
    const std::string lowerHeaders = Lower(originalHeaders);
    const size_t locationAt = lowerHeaders.find("\r\nlocation:");
    if (locationAt != std::string::npos) {
        const size_t valueStart = locationAt + 11;
        const size_t valueEnd = originalHeaders.find("\r\n", valueStart);
        size_t first = valueStart;
        while (first < valueEnd && (originalHeaders[first] == ' ' || originalHeaders[first] == '\t'))
            ++first;
        if (valueEnd != std::string::npos)
            response.location = originalHeaders.substr(first, valueEnd - first);
    }

    const std::string wireBody = raw.substr(headerEnd + 4);
    if (lowerHeaders.find("\r\ntransfer-encoding: chunked") != std::string::npos) {
        if (!Dechunk(wireBody, response.body)) {
            error = "incomplete or invalid chunked HTTP response";
            return false;
        }
    } else {
        response.body = wireBody;
        const size_t lengthAt = lowerHeaders.find("\r\ncontent-length:");
        if (lengthAt != std::string::npos) {
            const size_t valueAt = lengthAt + 17;
            const unsigned long expected = std::strtoul(lowerHeaders.c_str() + valueAt, nullptr, 10);
            if (expected > kMaxReply || response.body.size() < expected) {
                error = "incomplete HTTP response body";
                return false;
            }
            response.body.resize(static_cast<size_t>(expected));
        }
    }
    return true;
}

} // namespace XenonNowXsdk
