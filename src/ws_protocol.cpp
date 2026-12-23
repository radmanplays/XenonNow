#include "ws_protocol.h"

#include <map>
#include <string>

namespace {
bool IsTokenChar(unsigned char c)
{
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
        (c >= 'a' && c <= 'z'))
        return true;
    return c == '!' || c == '#' || c == '$' || c == '%' || c == '&' ||
        c == '\'' || c == '*' || c == '+' || c == '-' || c == '.' ||
        c == '^' || c == '_' || c == 0x60 || c == '|' || c == '~';
}

std::string LowerAscii(const std::string& value)
{
    std::string result = value;
    for (size_t i = 0; i < result.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(result[i]);
        if (c >= 'A' && c <= 'Z')
            result[i] = static_cast<char>(c - 'A' + 'a');
    }
    return result;
}

std::string TrimAscii(const std::string& value)
{
    size_t first = value.find_first_not_of(" \t");
    if (first == std::string::npos)
        return std::string();
    size_t last = value.find_last_not_of(" \t");
    return value.substr(first, last - first + 1);
}

bool HasToken(const std::string& values, const char* wanted)
{
    size_t at = 0;
    while (at <= values.size()) {
        size_t end = values.find(',', at);
        if (end == std::string::npos)
            end = values.size();
        if (LowerAscii(TrimAscii(values.substr(at, end - at))) == wanted)
            return true;
        if (end == values.size())
            break;
        at = end + 1;
    }
    return false;
}
} // namespace

bool WsValidateUpgradeResponse(const std::string& headers,
                               const std::string& expectedAccept,
                               const std::string& requestedProtocol,
                               std::string& error)
{
    error.clear();
    const size_t statusEnd = headers.find("\r\n");
    if (statusEnd == std::string::npos) {
        error = "malformed WebSocket status line";
        return false;
    }
    const std::string status = headers.substr(0, statusEnd);
    if (status.size() < 12 || status.compare(0, 12, "HTTP/1.1 101") != 0 ||
        (status.size() > 12 && status[12] != ' ')) {
        error = "WebSocket refused: " + status;
        return false;
    }

    std::map<std::string, std::string> values;
    size_t at = statusEnd + 2;
    while (at < headers.size()) {
        const size_t end = headers.find("\r\n", at);
        if (end == std::string::npos || end == at)
            break;
        const std::string line = headers.substr(at, end - at);
        const size_t colon = line.find(':');
        if (colon == std::string::npos || colon == 0 ||
            line[0] == ' ' || line[0] == '\t') {
            error = "malformed WebSocket response header";
            return false;
        }
        for (size_t i = 0; i < colon; ++i) {
            if (!IsTokenChar(static_cast<unsigned char>(line[i]))) {
                error = "invalid WebSocket response header name";
                return false;
            }
        }
        const std::string key = LowerAscii(line.substr(0, colon));
        const std::string value = TrimAscii(line.substr(colon + 1));
        for (size_t i = 0; i < value.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(value[i]);
            if ((c < 0x20 && c != '\t') || c == 0x7f) {
                error = "invalid control character in WebSocket response header";
                return false;
            }
        }
        if (values.find(key) != values.end() &&
            (key == "upgrade" || key == "connection" ||
             key == "sec-websocket-accept" || key == "sec-websocket-protocol")) {
            error = "duplicate WebSocket response header";
            return false;
        }
        values[key] = value;
        at = end + 2;
    }

    const auto upgrade = values.find("upgrade");
    const auto connection = values.find("connection");
    const auto accept = values.find("sec-websocket-accept");
    const auto protocol = values.find("sec-websocket-protocol");
    if (upgrade == values.end() || connection == values.end() ||
        accept == values.end() || protocol == values.end()) {
        error = "WebSocket response is missing a required upgrade header";
        return false;
    }
    if (LowerAscii(upgrade->second) != "websocket" ||
        !HasToken(connection->second, "upgrade") ||
        accept->second != expectedAccept ||
        protocol->second != requestedProtocol) {
        error = "WebSocket handshake validation failed";
        return false;
    }
    return true;
}
