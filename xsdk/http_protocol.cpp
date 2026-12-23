#include "http_protocol.h"

#include <cstddef>
#include <limits>
#include <string>
#include <vector>

namespace XenonNowXsdk {
namespace {
const size_t kMaxReply = 32U * 1024U * 1024U;

bool IsTokenChar(unsigned char c)
{
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
        (c >= 'a' && c <= 'z'))
        return true;
    return std::string("!#$%&'*+-.^_`|~").find(static_cast<char>(c)) != std::string::npos;
}

std::string Lower(const std::string& value)
{
    std::string result = value;
    for (size_t i = 0; i < result.size(); ++i) {
        if (result[i] >= 'A' && result[i] <= 'Z')
            result[i] = static_cast<char>(result[i] - 'A' + 'a');
    }
    return result;
}

std::string TrimOws(const std::string& value)
{
    size_t first = 0, last = value.size();
    while (first < last && (value[first] == ' ' || value[first] == '\t'))
        ++first;
    while (last > first && (value[last - 1] == ' ' || value[last - 1] == '\t'))
        --last;
    return value.substr(first, last - first);
}

bool ParseDecimal(const std::string& value, size_t& result)
{
    if (value.empty())
        return false;
    size_t parsed = 0;
    for (size_t i = 0; i < value.size(); ++i) {
        if (value[i] < '0' || value[i] > '9')
            return false;
        const size_t digit = static_cast<size_t>(value[i] - '0');
        if (parsed > (kMaxReply - digit) / 10)
            return false;
        parsed = parsed * 10 + digit;
    }
    result = parsed;
    return true;
}

bool ParseChunked(const std::string& input, std::string& output)
{
    size_t cursor = 0;
    output.clear();
    for (;;) {
        const size_t lineEnd = input.find("\r\n", cursor);
        if (lineEnd == std::string::npos)
            return false;
        const std::string line = input.substr(cursor, lineEnd - cursor);
        const size_t extension = line.find(';');
        const std::string number = line.substr(0, extension);
        if (number.empty())
            return false;
        size_t chunkSize = 0;
        for (size_t i = 0; i < number.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(number[i]);
            unsigned int digit;
            if (c >= '0' && c <= '9') digit = c - '0';
            else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
            else return false;
            if (chunkSize > (kMaxReply - digit) / 16)
                return false;
            chunkSize = chunkSize * 16 + digit;
        }
        if (extension != std::string::npos) {
            for (size_t i = extension + 1; i < line.size(); ++i) {
                const unsigned char c = static_cast<unsigned char>(line[i]);
                if (c < 0x20 || c == 0x7f)
                    return false;
            }
        }
        cursor = lineEnd + 2;
        if (chunkSize == 0) {
            // A zero chunk is followed by zero or more trailer fields and an
            // empty line. Do not accept bytes after the terminal empty line.
            for (;;) {
                const size_t trailerEnd = input.find("\r\n", cursor);
                if (trailerEnd == std::string::npos)
                    return false;
                if (trailerEnd == cursor)
                    return trailerEnd + 2 == input.size();
                const std::string trailer = input.substr(cursor, trailerEnd - cursor);
                const size_t colon = trailer.find(':');
                if (colon == std::string::npos || colon == 0)
                    return false;
                for (size_t i = 0; i < colon; ++i) {
                    if (!IsTokenChar(static_cast<unsigned char>(trailer[i])))
                        return false;
                }
                const std::string name = Lower(trailer.substr(0, colon));
                if (name == "content-length" || name == "transfer-encoding" ||
                    name == "host" || name == "trailer")
                    return false;
                for (size_t i = colon + 1; i < trailer.size(); ++i) {
                    const unsigned char c = static_cast<unsigned char>(trailer[i]);
                    if ((c < 0x20 && c != '\t') || c == 0x7f)
                        return false;
                }
                cursor = trailerEnd + 2;
            }
        }
        if (chunkSize > input.size() - cursor ||
            input.size() - cursor - chunkSize < 2 ||
            output.size() > kMaxReply - chunkSize)
            return false;
        output.append(input, cursor, chunkSize);
        cursor += chunkSize;
        if (input.compare(cursor, 2, "\r\n") != 0)
            return false;
        cursor += 2;
    }
}
} // namespace

bool ParseHttpResponse(const std::string& method, const std::string& raw,
                       HttpResponse& response, std::string& error)
{
    response.status = 0;
    response.body.clear();
    response.location.clear();
    error.clear();

    if (raw.size() > kMaxReply || raw.size() < 12 ||
        raw.compare(0, 5, "HTTP/") != 0) {
        error = "server returned an invalid HTTP response";
        return false;
    }
    const size_t headerEnd = raw.find("\r\n\r\n");
    const size_t statusEnd = raw.find("\r\n");
    if (headerEnd == std::string::npos || statusEnd == std::string::npos ||
        statusEnd > headerEnd) {
        error = "server returned an incomplete HTTP header";
        return false;
    }

    const std::string statusLine = raw.substr(0, statusEnd);
    if ((statusLine.compare(0, 9, "HTTP/1.0 ") != 0 &&
         statusLine.compare(0, 9, "HTTP/1.1 ") != 0) ||
        statusLine.size() < 12 ||
        statusLine[9] < '1' || statusLine[9] > '5' ||
        statusLine[10] < '0' || statusLine[10] > '9' ||
        statusLine[11] < '0' || statusLine[11] > '9' ||
        (statusLine.size() > 12 && statusLine[12] != ' ')) {
        error = "server returned an invalid HTTP status line";
        return false;
    }
    response.status = (statusLine[9] - '0') * 100 +
                      (statusLine[10] - '0') * 10 + (statusLine[11] - '0');
    if (response.status < 200) {
        error = "interim HTTP responses are not supported";
        return false;
    }

    bool haveLength = false, haveTransferEncoding = false, haveLocation = false;
    size_t expectedLength = 0;
    std::string transferEncoding;
    size_t cursor = statusEnd + 2;
    while (cursor < headerEnd) {
        const size_t lineEnd = raw.find("\r\n", cursor);
        if (lineEnd == std::string::npos || lineEnd > headerEnd || lineEnd == cursor) {
            error = "server returned a malformed HTTP header";
            return false;
        }
        const std::string line = raw.substr(cursor, lineEnd - cursor);
        if (line[0] == ' ' || line[0] == '\t') {
            error = "obsolete folded HTTP headers are not supported";
            return false;
        }
        const size_t colon = line.find(':');
        if (colon == std::string::npos || colon == 0) {
            error = "server returned a malformed HTTP header";
            return false;
        }
        for (size_t i = 0; i < colon; ++i) {
            if (!IsTokenChar(static_cast<unsigned char>(line[i]))) {
                error = "server returned an invalid HTTP header name";
                return false;
            }
        }
        const std::string name = Lower(line.substr(0, colon));
        const std::string value = TrimOws(line.substr(colon + 1));
        for (size_t i = 0; i < value.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(value[i]);
            if ((c < 0x20 && c != '\t') || c == 0x7f) {
                error = "server returned an invalid HTTP header value";
                return false;
            }
        }
        if (name == "content-length") {
            size_t parsed = 0;
            if (haveLength || !ParseDecimal(value, parsed)) {
                error = "invalid or duplicate HTTP Content-Length";
                return false;
            }
            haveLength = true;
            expectedLength = parsed;
        } else if (name == "transfer-encoding") {
            if (haveTransferEncoding) {
                error = "duplicate HTTP Transfer-Encoding";
                return false;
            }
            haveTransferEncoding = true;
            transferEncoding = Lower(value);
        } else if (name == "location") {
            if (haveLocation) {
                error = "duplicate HTTP Location";
                return false;
            }
            haveLocation = true;
            response.location = value;
        }
        cursor = lineEnd + 2;
    }

    if (haveLength && haveTransferEncoding) {
        error = "conflicting HTTP response framing headers";
        return false;
    }
    const std::string wireBody = raw.substr(headerEnd + 4);
    if (method == "HEAD" || response.status == 204 || response.status == 304) {
        if (!wireBody.empty()) {
            error = "body is not permitted for this HTTP response";
            return false;
        }
        return true;
    }

    if (haveTransferEncoding) {
        if (transferEncoding != "chunked") {
            error = "unsupported HTTP Transfer-Encoding";
            return false;
        }
        if (!ParseChunked(wireBody, response.body)) {
            error = "incomplete or invalid chunked HTTP response";
            return false;
        }
    } else if (haveLength) {
        if (wireBody.size() != expectedLength) {
            error = "HTTP response body does not match Content-Length";
            return false;
        }
        response.body = wireBody;
    } else {
        response.body = wireBody;
    }
    return true;
}

} // namespace XenonNowXsdk
