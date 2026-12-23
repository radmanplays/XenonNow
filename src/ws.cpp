#include "ws.h"
#include "ws_protocol.h"

#if defined(XENONNOW_XSDK)
#include "net_xsdk.h"
#include "../xsdk/platform_legacy_xsdk.h"
#else
#include "net.h"
#include "platform.h"
#endif

#include <mbedtls/sha1.h>
#include <cctype>
#include <cstdint>
#include <new>
#include <string>

struct WebSocket {
    TlsConnection* tls;
    std::string pending;
    std::string fragmentedText;
    bool fragmentedMessage;
};

namespace {
const size_t kMaxFrameBytes = 4U * 1024U * 1024U;
const size_t kMaxHandshakeBytes = 16U * 1024U;
const char kWebSocketGuid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

std::string Base64(const unsigned char* data, size_t length)
{
    static const char table[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string output;
    for (size_t i = 0; i < length; i += 3) {
        const unsigned int a = data[i];
        const unsigned int b = i + 1 < length ? data[i + 1] : 0;
        const unsigned int c = i + 2 < length ? data[i + 2] : 0;
        const unsigned int value = (a << 16) | (b << 8) | c;
        output += table[(value >> 18) & 63];
        output += table[(value >> 12) & 63];
        output += i + 1 < length ? table[(value >> 6) & 63] : '=';
        output += i + 2 < length ? table[value & 63] : '=';
    }
    return output;
}

std::string ExpectedWebSocketAccept(const std::string& key)
{
    const std::string input = key + kWebSocketGuid;
    unsigned char digest[20];
#if defined(XENONNOW_XSDK)
    mbedtls_sha1(reinterpret_cast<const unsigned char*>(input.data()),
                 input.size(), digest);
#else
    if (mbedtls_sha1_ret(reinterpret_cast<const unsigned char*>(input.data()),
                         input.size(), digest) != 0)
        return std::string();
#endif
    return Base64(digest, sizeof(digest));
}

bool HasHeaderControl(const std::string& value)
{
    for (size_t i = 0; i < value.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(value[i]);
        if (c < 0x20 || c == 0x7f)
            return true;
    }
    return false;
}

bool HasLineBreak(const std::string& value)
{
    return value.find('\r') != std::string::npos ||
           value.find('\n') != std::string::npos;
}

bool IsSubprotocolToken(const std::string& value)
{
    if (value.empty())
        return false;
    for (size_t i = 0; i < value.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(value[i]);
        const bool alphaNumeric = (c >= '0' && c <= '9') ||
            (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        const bool punctuation = c == '!' || c == '#' || c == '$' ||
            c == '%' || c == '&' || c == '\'' || c == '*' || c == '+' ||
            c == '-' || c == '.' || c == '^' || c == '_' || c == 0x60 ||
            c == '|' || c == '~';
        if (!alphaNumeric && !punctuation)
            return false;
    }
    return true;
}

// Reads until pending holds count bytes. 0 means timeout; -1 means closed/error.
int Fill(WebSocket* ws, size_t count)
{
    char buffer[4096];
    while (ws->pending.size() < count) {
        const int received = TlsRead(ws->tls, buffer, sizeof(buffer));
        if (received == -2)
            return 0;
        if (received <= 0)
            return -1;
        ws->pending.append(buffer, static_cast<size_t>(received));
    }
    return 1;
}

bool SendFrame(WebSocket* ws, unsigned char opcode, const std::string& payload)
{
    if (!ws || !ws->tls || payload.size() > kMaxFrameBytes)
        return false;
    const bool control = (opcode & 0x08) != 0;
    if (control && payload.size() > 125)
        return false;
    if (opcode != 0x1 && opcode != 0x8 && opcode != 0x9 && opcode != 0xA)
        return false;

    std::string frame;
    frame += static_cast<char>(0x80 | opcode);
    const size_t length = payload.size();
    if (length < 126) {
        frame += static_cast<char>(0x80 | length);
    } else if (length < 65536) {
        frame += static_cast<char>(0x80 | 126);
        frame += static_cast<char>(length >> 8);
        frame += static_cast<char>(length);
    } else {
        frame += static_cast<char>(0x80 | 127);
        const uint64_t wideLength = static_cast<uint64_t>(length);
        for (int shift = 56; shift >= 0; shift -= 8)
            frame += static_cast<char>(wideLength >> shift);
    }

    unsigned char mask[4];
    RandomBytes(mask, sizeof(mask));
    frame.append(reinterpret_cast<const char*>(mask), sizeof(mask));
    for (size_t i = 0; i < length; ++i) {
        const unsigned char byte = static_cast<unsigned char>(payload[i]);
        frame += static_cast<char>(byte ^ mask[i & 3]);
    }
    return TlsWrite(ws->tls, frame.data(), frame.size());
}
} // namespace

WebSocket* WsConnect(const std::string& host, int port, const std::string& path,
                     const std::string& protocol, const std::string& origin,
                     const std::string& userAgent, std::string& error)
{
    error.clear();
    if (host.empty() || port < 1 || port > 65535 ||
        path.empty() || path[0] != '/' || path.size() > 8192 ||
        HasHeaderControl(host) || HasHeaderControl(origin) ||
        HasHeaderControl(userAgent) || HasLineBreak(path) ||
        !IsSubprotocolToken(protocol)) {
        error = "invalid WebSocket connection parameters";
        return nullptr;
    }
    for (size_t i = 0; i < path.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(path[i]);
        if (c <= 0x20 || c == 0x7f || c == '#') {
            error = "invalid WebSocket request target";
            return nullptr;
        }
    }

    TlsConnection* tls = TlsConnect(host, port, error);
    if (!tls)
        return nullptr;

    unsigned char nonce[16];
    RandomBytes(nonce, sizeof(nonce));
    const std::string key = Base64(nonce, sizeof(nonce));
    const std::string expectedAccept = ExpectedWebSocketAccept(key);
    if (expectedAccept.empty()) {
        error = "computing WebSocket handshake digest failed";
        TlsClose(tls);
        return nullptr;
    }

    std::string hostHeader = host;
    if (port != 443)
        hostHeader += ":" + std::to_string(port);
    const std::string request =
        "GET " + path + " HTTP/1.1\r\nHost: " + hostHeader +
        "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " +
        key + "\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Protocol: " +
        protocol + "\r\nOrigin: " + origin + "\r\nUser-Agent: " +
        userAgent + "\r\n\r\n";
    if (!TlsWrite(tls, request.data(), request.size())) {
        error = "sending the WebSocket handshake failed";
        TlsClose(tls);
        return nullptr;
    }

    WebSocket* ws = new (std::nothrow) WebSocket;
    if (!ws) {
        error = "not enough memory for WebSocket";
        TlsClose(tls);
        return nullptr;
    }
    ws->tls = tls;
    ws->fragmentedMessage = false;

    size_t end = std::string::npos;
    while ((end = ws->pending.find("\r\n\r\n")) == std::string::npos) {
        if (ws->pending.size() >= kMaxHandshakeBytes ||
            Fill(ws, ws->pending.size() + 1) != 1) {
            error = "no complete WebSocket handshake reply";
            WsClose(ws);
            return nullptr;
        }
    }

    const std::string headerBlock = ws->pending.substr(0, end + 2);
    if (!WsValidateUpgradeResponse(headerBlock, expectedAccept, protocol, error)) {
        WsClose(ws);
        return nullptr;
    }
    ws->pending.erase(0, end + 4);
    return ws;
}

bool WsSend(WebSocket* ws, const std::string& text)
{
    return SendFrame(ws, 0x1, text);
}

int WsReceive(WebSocket* ws, std::string& text, unsigned int timeoutMs)
{
    if (!ws || !ws->tls)
        return -1;
    TlsSetTimeout(ws->tls, timeoutMs);
    text.clear();

    while (true) {
        int result = Fill(ws, 2);
        if (result != 1)
            return result;

        const unsigned char* p =
            reinterpret_cast<const unsigned char*>(ws->pending.data());
        const bool final = (p[0] & 0x80) != 0;
        const unsigned char reserved = p[0] & 0x70;
        const unsigned char opcode = p[0] & 0x0f;
        const bool masked = (p[1] & 0x80) != 0;
        uint64_t length = p[1] & 0x7f;
        size_t headerLength = 2;

        // Server frames are unmasked; reserved bits need a negotiated extension.
        if (reserved != 0 || masked)
            return -1;
        if (opcode != 0x0 && opcode != 0x1 && opcode != 0x2 &&
            opcode != 0x8 && opcode != 0x9 && opcode != 0xA)
            return -1;

        if (length == 126) {
            if ((result = Fill(ws, 4)) != 1)
                return result;
            p = reinterpret_cast<const unsigned char*>(ws->pending.data());
            length = (static_cast<uint64_t>(p[2]) << 8) | p[3];
            headerLength = 4;
            if (length < 126)
                return -1;
        } else if (length == 127) {
            if ((result = Fill(ws, 10)) != 1)
                return result;
            p = reinterpret_cast<const unsigned char*>(ws->pending.data());
            if ((p[2] & 0x80) != 0)
                return -1;
            length = 0;
            for (int i = 0; i < 8; ++i)
                length = (length << 8) | p[2 + i];
            headerLength = 10;
            if (length < 65536)
                return -1;
        }

        const bool control = (opcode & 0x08) != 0;
        if (length > kMaxFrameBytes || (control && (!final || length > 125)))
            return -1;
        if (opcode == 0x8 && length == 1)
            return -1;
        if (opcode == 0x0 && !ws->fragmentedMessage)
            return -1;
        if ((opcode == 0x1 || opcode == 0x2) && ws->fragmentedMessage)
            return -1;
        if (opcode == 0x2)
            return -1; // NVST signalling carries text only.

        // After a frame header arrives, allow a bounded interval for its payload.
        TlsSetTimeout(ws->tls, 15000);
        if ((result = Fill(ws, headerLength + static_cast<size_t>(length))) != 1)
            return -1;
        const std::string payload =
            ws->pending.substr(headerLength, static_cast<size_t>(length));
        ws->pending.erase(0, headerLength + static_cast<size_t>(length));
        TlsSetTimeout(ws->tls, timeoutMs);

        if (opcode == 0x8) {
            SendFrame(ws, 0x8, payload);
            return -1;
        }
        if (opcode == 0x9) {
            if (!SendFrame(ws, 0xA, payload))
                return -1;
            continue;
        }
        if (opcode == 0xA)
            continue;

        if (opcode == 0x1) {
            ws->fragmentedText = payload;
            ws->fragmentedMessage = !final;
        } else {
            if (ws->fragmentedText.size() + payload.size() > kMaxFrameBytes)
                return -1;
            ws->fragmentedText += payload;
            if (final)
                ws->fragmentedMessage = false;
        }
        if (final) {
            text.swap(ws->fragmentedText);
            ws->fragmentedText.clear();
            ws->fragmentedMessage = false;
            return 1;
        }
    }
}

bool WsReadable(WebSocket* ws)
{
    return ws && (!ws->pending.empty() || (ws->tls && TlsReadable(ws->tls)));
}

void WsClose(WebSocket* ws)
{
    if (!ws)
        return;
    if (ws->tls) {
        SendFrame(ws, 0x8, std::string());
        TlsClose(ws->tls);
    }
    delete ws;
}
