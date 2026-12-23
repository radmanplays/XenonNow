#pragma once
#include <string>
#if defined(XENONNOW_XSDK)
#include "net_xsdk.h"
#include "../xsdk/platform_legacy_xsdk.h"
#else
#include "platform.h"
#endif

#if !defined(XENONNOW_XSDK)
// TLS 1.2 client over a TCP socket (mbedTLS). Certificates are checked against src/ca_roots.h and the host name.
struct TlsConnection;

// A dotted address or a host name through XNet's DNS
bool NetResolve(const std::string& host, IN_ADDR& address, std::string& error);

// Sets up the random generator and the trusted roots, call once after NetInit
bool TlsInit();
// The seeded mbedtls_ctr_drbg_context, for mbedtls_ctr_drbg_random elsewhere (DTLS, key generation)
void* TlsRandomContext();
// An mbedTLS error code as "-0xNNNN text"
std::string TlsError(int code);

// A proxy for API requests (OpenNOW's session proxy): an HTTP proxy that takes CONNECT, or a SOCKS5 one. It's written
// [http:// or socks5://][user:password@]host:port; without a scheme it's HTTP.
enum ProxyType { PROXY_NONE, PROXY_HTTP, PROXY_SOCKS5 };
struct Proxy {
	ProxyType type;
	std::string host, user, password;
	int port;
};
// False with a reason when text isn't a proxy address; an empty text is PROXY_NONE
bool ProxyParse(const std::string& text, Proxy& proxy, std::string& error);

// Through proxy when it's given and not PROXY_NONE: the proxy only carries the bytes, TLS still checks host's certificate
TlsConnection* TlsConnect(const std::string& host, int port, std::string& error, const Proxy* proxy = nullptr);
// Returns false on any error
bool TlsWrite(TlsConnection* connection, const void* data, size_t length);
// Returns the bytes read, 0 when the peer closed, -1 on error, -2 when nothing arrived within the timeout
int TlsRead(TlsConnection* connection, void* buffer, size_t length);
void TlsSetTimeout(TlsConnection* connection, unsigned int ms);
// True when a read would return something right away
bool TlsReadable(TlsConnection* connection);
void TlsClose(TlsConnection* connection);

#endif // !XENONNOW_XSDK
