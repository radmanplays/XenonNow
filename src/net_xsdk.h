#pragma once

#include <cstddef>
#include <string>
#include <netinet/in.h>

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

// Compatibility services used by the existing ICE/DTLS transport.
bool NetInit();
struct in_addr NetLocalAddress();
int OpenSocket(int socketType, int protocol);
bool NetResolve(const std::string& host, struct in_addr& address, std::string& error);
bool ProxyParse(const std::string& text, Proxy& proxy, std::string& error);
bool TlsInit();
void* TlsRandomContext();
std::string TlsError(int errorCode);

TlsConnection* TlsConnect(const std::string& host, int port,
                          std::string& error, const Proxy* proxy = nullptr);
bool TlsWrite(TlsConnection* connection, const void* data, size_t length);
int TlsRead(TlsConnection* connection, void* buffer, size_t length);
void TlsSetTimeout(TlsConnection* connection, unsigned int milliseconds);
bool TlsReadable(TlsConnection* connection);
void TlsClose(TlsConnection* connection);
