#pragma once

#include <cstddef>
#include <string>

// XSDK implementation of the small TLS API consumed by src/ws.cpp.
// Proxy tunnelling remains unsupported and is rejected explicitly.
enum ProxyType { PROXY_NONE, PROXY_HTTP, PROXY_SOCKS5 };
struct Proxy {
    ProxyType type;
    std::string host;
    std::string user;
    std::string password;
    int port;
};

struct TlsConnection;

TlsConnection* TlsConnect(const std::string& host, int port,
                          std::string& error, const Proxy* proxy = nullptr);
bool TlsWrite(TlsConnection* connection, const void* data, size_t length);
int TlsRead(TlsConnection* connection, void* buffer, size_t length);
void TlsSetTimeout(TlsConnection* connection, unsigned int milliseconds);
bool TlsReadable(TlsConnection* connection);
void TlsClose(TlsConnection* connection);
