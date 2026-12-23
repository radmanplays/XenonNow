// WebRTC media transport for GeForce NOW without a WebRTC stack: ICE (RFC 8445) as the controlling agent towards an
// ICE-lite server, DTLS 1.2 with use_srtp (RFC 5764) through mbedTLS, and SRTP (RFC 3711) decryption.
#include "webrtc.h"
#if defined(XENONNOW_XSDK)
#include "net_xsdk.h"
#include "../xsdk/platform_legacy_xsdk.h"
#include "../xsdk/platform_xsdk.h"
#include <strings.h>
#define _stricmp strcasecmp
typedef socklen_t XenonSocklen;
#else
#include "net.h"
typedef int XenonSocklen;
#endif
#include "sctp.h"
#include "input.h"
#include <mbedtls/ssl.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/pk.h>
#include <mbedtls/ecp.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/sha256.h>
#include <mbedtls/md.h>
#include <mbedtls/aes.h>
#include <stdio.h>
#include <string.h>
#include <deque>
#include <vector>

namespace {

const uint32_t STUN_MAGIC = 0x2112A442;
const int MAX_SSRCS = 8;
const int DTLS_TIMEOUT_MS = 15000;
const int ICE_TIMEOUT_MS = 20000;
// Video packets are held in sequence order this long for a retransmission before they count as lost
const int REORDER_SLOTS = 1024;
const int NACK_RETRY_MS = 40;
const int NACK_TRIES = 4;
const int GIVE_UP_MS = 250;
const int PLI_INTERVAL_MS = 400;
const int REPORT_INTERVAL_MS = 500;
const int TWCC_INTERVAL_MS = 50;
const int TWCC_MAX_PACKETS = 500;

struct Timer {
	DWORD start;
	uint32_t intermediateMs, finalMs;
};

// SRTP receive state for one SSRC (RFC 3711 3.3.1)
struct SsrcState {
	uint32_t ssrc, roc;
	uint16_t highestSeq;
	bool used;
};

struct SrtpKeys {
	mbedtls_aes_context aes;
	mbedtls_md_context_t hmac;
	unsigned char salt[14];
	size_t tagLength;
};

// One video packet waiting for its turn
struct Slot {
	bool used;
	bool marker;
	uint16_t seq;
	uint16_t length;
	uint32_t timestamp;
	unsigned char data[1400];
};

struct Arrival {
	uint16_t seq;
	uint64_t us;
};

struct Missing {
	uint16_t seq;
	DWORD lastNack;
	DWORD detected;
	int tries;
};

}  // namespace

struct Media {
	SOCKET socket, controlSocket;
	int localPort;
	bool proxyEnabled;
	sockaddr_in relay;
	std::string ufrag, pwd, fingerprint;
	std::string remoteUfrag, remotePwd, remoteFingerprint;
	int videoPt, rtxPt, audioPt;
	sockaddr_in target;
	bool haveTarget;

	// ICE
	unsigned char tieBreaker[8];
	unsigned char transactions[8][12];
	DWORD transactionSent[8];
	int nextTransaction;
	DWORD lastCheck, iceStart;
	unsigned int checksSent;
	bool iceConnected;

	// DTLS
	mbedtls_pk_context key;
	mbedtls_x509_crt cert;
	mbedtls_ssl_config conf;
	mbedtls_ssl_context ssl;
	Timer timer;
	std::deque<std::string> dtlsQueue;
	unsigned char master[48], clientRandom[32], serverRandom[32];
	mbedtls_tls_prf_types prfType;
	bool keysExported, dtlsStarted, dtlsConnected;
	DWORD dtlsStart;
	unsigned int dataChannelBytes;

	// SRTP
	SrtpKeys in;
	bool srtpReady;
	SsrcState ssrcs[MAX_SSRCS];
	bool spsLogged;

	VideoSink videoSink;
	void* videoContext;
	AudioSink audioSink;
	void* audioContext;

	// Video receive side: packets are delivered in sequence order, gaps are NACKed and wait for RTX
	Slot* slots;
	bool videoStarted;
	uint16_t deliverSeq, highestSeq;
	DWORD stalledSince;
	std::deque<Missing> missing;
	uint32_t videoSsrc;
	uint32_t received, cycles, baseSeq, lastExpected, lastReceived;

	// Transport-wide congestion control: arrival times of every packet, reported every 50 ms
	int twccId;
	std::vector<Arrival> arrivals;
	bool twccStarted;
	uint16_t twccNext;
	unsigned char twccCount;
	DWORD lastTwcc;

	// Data channels: SCTP inside DTLS, our input channels and the server's control channel
	Sctp* sctp;
	int inputStream, partialStream;
	bool inputReady;
	InputEncoder* input;

	// Diagnostics, peaks since MediaTakePeaks
	DWORD lastRead;
	MediaPeaks peaks;

	// Outgoing SRTCP
	SrtpKeys rtcpOut;
	uint32_t ownSsrc, rtcpIndex;
	DWORD lastPli, lastReport;

	MediaStats stats;
	std::string failure;
};

namespace {

unsigned int AddressByte(const IN_ADDR& address, unsigned int index) {
	const unsigned char* bytes = (const unsigned char*)&address.s_addr;
	return bytes[index & 3];
}

void Put16(unsigned char* p, unsigned int v) {
	p[0] = (unsigned char)(v >> 8);
	p[1] = (unsigned char)v;
}

void Put32(unsigned char* p, uint32_t v) {
	p[0] = (unsigned char)(v >> 24);
	p[1] = (unsigned char)(v >> 16);
	p[2] = (unsigned char)(v >> 8);
	p[3] = (unsigned char)v;
}

unsigned int Get16(const unsigned char* p) {
	return (p[0] << 8) | p[1];
}

uint32_t Get32(const unsigned char* p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

std::string FingerprintOf(const unsigned char* der, size_t length) {
	unsigned char hash[32];
	#if defined(XENONNOW_XSDK)
	mbedtls_sha256(der, length, hash, 0);
#else
	mbedtls_sha256_ret(der, length, hash, 0);
#endif
	static const char digits[] = "0123456789ABCDEF";
	std::string text;
	for (int i = 0; i < 32; i++) {
		if (i)
			text += ':';
		text += digits[hash[i] >> 4];
		text += digits[hash[i] & 15];
	}
	return text;
}

std::string RandomToken(size_t length) {
	static const char chars[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
	unsigned char bytes[64];
	RandomBytes(bytes, length);
	std::string token;
	for (size_t i = 0; i < length; i++)
		token += chars[bytes[i] % (sizeof(chars) - 1)];
	return token;
}

void Fail(Media* m, const std::string& why) {
	if (m->failure.empty()) {
		m->failure = why;
		Log("Media: %s", why.c_str());
	}
}

bool SocketSendAll(SOCKET socket, const unsigned char* data, size_t length) {
	size_t sent = 0;
	while (sent < length) {
		int n = send(socket, (const char*)data + sent, (int)(length - sent), 0);
		if (n <= 0)
			return false;
		sent += n;
	}
	return true;
}

bool SocketReceiveAll(SOCKET socket, unsigned char* data, size_t length) {
	size_t received = 0;
	while (received < length) {
		int n = recv(socket, (char*)data + received, (int)(length - received), 0);
		if (n <= 0)
			return false;
		received += n;
	}
	return true;
}

// Opens a SOCKS5 UDP association. The TCP control socket must stay open for the life of the relay.
bool SetupSocks5Udp(Media* m, const Proxy& proxy, IN_ADDR& proxyAddress, IN_ADDR& bindAddress, std::string& error) {
	if (!NetResolve(proxy.host, proxyAddress, error))
		return false;
	m->controlSocket = OpenSocket(SOCK_STREAM, IPPROTO_TCP);
	if (m->controlSocket == INVALID_SOCKET) {
		error = "couldn't create the SOCKS5 control socket";
		return false;
	}
	sockaddr_in server;
	memset(&server, 0, sizeof(server));
	server.sin_family = AF_INET;
	server.sin_addr = proxyAddress;
	server.sin_port = htons((uint16_t)proxy.port);
	if (connect(m->controlSocket, (sockaddr*)&server, sizeof(server)) == SOCKET_ERROR) {
		char message[128];
		_snprintf(message, sizeof(message), "couldn't connect to SOCKS5 proxy (%d)", WSAGetLastError());
		message[sizeof(message) - 1] = 0;
		error = message;
		return false;
	}
	DWORD timeout = 10000;
	setsockopt(m->controlSocket, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));
	setsockopt(m->controlSocket, SOL_SOCKET, SO_SNDTIMEO, (const char*)&timeout, sizeof(timeout));
	// SOCKS5 keeps the UDP association alive for as long as this TCP control connection stays open.
	BOOL keepAlive = TRUE;
	setsockopt(m->controlSocket, SOL_SOCKET, SO_KEEPALIVE, (const char*)&keepAlive, sizeof(keepAlive));
	sockaddr_in local;
	XenonSocklen localLength = sizeof(local);
	if (getsockname(m->controlSocket, (sockaddr*)&local, &localLength) == SOCKET_ERROR) {
		error = "couldn't read the local SOCKS5 connection address";
		return false;
	}
	bindAddress = local.sin_addr;

	// Offer exactly the authentication method that matches the configured credentials.
	if (!proxy.user.empty() && (proxy.user.size() > 255 || proxy.password.empty() || proxy.password.size() > 255)) {
		error = "SOCKS5 username must be 1-255 bytes and password must be 1-255 bytes";
		return false;
	}
	const unsigned char hello[3] = { 5, 1, (unsigned char)(proxy.user.empty() ? 0 : 2) };
	if (!SocketSendAll(m->controlSocket, hello, sizeof(hello))) {
		error = "couldn't send the SOCKS5 greeting";
		return false;
	}
	unsigned char reply[262];
	if (!SocketReceiveAll(m->controlSocket, reply, 2) || reply[0] != 5) {
		error = "no SOCKS5 greeting response";
		return false;
	}
	if (reply[1] == 2 && !proxy.user.empty()) {
		std::string auth(1, '\x01');
		auth += (char)proxy.user.size();
		auth += proxy.user;
		auth += (char)proxy.password.size();
		auth += proxy.password;
		if (!SocketSendAll(m->controlSocket, (const unsigned char*)auth.data(), auth.size()) ||
			!SocketReceiveAll(m->controlSocket, reply, 2) || reply[0] != 1 || reply[1] != 0) {
			error = "SOCKS5 username/password authentication failed";
			return false;
		}
	} else if (reply[1] != (proxy.user.empty() ? 0 : 2)) {
		error = "SOCKS5 proxy selected an unsupported authentication method";
		return false;
	}

	// Bind the UDP socket before UDP ASSOCIATE so the request identifies the endpoint that will
	// actually send datagrams. Some SOCKS5 servers reject a wildcard 0.0.0.0:0 client endpoint.
	m->socket = OpenSocket(SOCK_DGRAM, IPPROTO_UDP);
	if (m->socket == INVALID_SOCKET) {
		error = "the media socket couldn't be created";
		return false;
	}
	unsigned short random;
	RandomBytes(&random, sizeof(random));
	sockaddr_in udpLocal;
	memset(&udpLocal, 0, sizeof(udpLocal));
	udpLocal.sin_family = AF_INET;
	udpLocal.sin_addr = bindAddress;
	for (int attempt = 0; attempt < 20; attempt++) {
		m->localPort = 50000 + (random + attempt * 7) % 10000;
		udpLocal.sin_port = htons((uint16_t)m->localPort);
		if (bind(m->socket, (sockaddr*)&udpLocal, sizeof(udpLocal)) == 0)
			break;
		m->localPort = 0;
	}
	if (!m->localPort) {
		error = "no free UDP port for media";
		return false;
	}

	// UDP ASSOCIATE: tell the proxy the exact local UDP endpoint used by this association.
	unsigned char request[10] = { 5, 3, 0, 1, 0, 0, 0, 0, 0, 0 };
	memcpy(&request[4], &bindAddress, 4);
	Put16(&request[8], (unsigned int)m->localPort);
	if (!SocketSendAll(m->controlSocket, request, sizeof(request)) || !SocketReceiveAll(m->controlSocket, reply, 4) ||
		reply[0] != 5 || reply[1] != 0 || reply[2] != 0) {
		error = "SOCKS5 UDP ASSOCIATE was refused or not supported";
		return false;
	}
	memset(&m->relay, 0, sizeof(m->relay));
	m->relay.sin_family = AF_INET;
	if (reply[3] == 1) {
		if (!SocketReceiveAll(m->controlSocket, reply, 6)) {
			error = "incomplete SOCKS5 UDP relay address";
			return false;
		}
		memcpy(&m->relay.sin_addr, reply, 4);
		m->relay.sin_port = htons((uint16_t)((reply[4] << 8) | reply[5]));
	} else if (reply[3] == 3) {
		if (!SocketReceiveAll(m->controlSocket, reply, 1)) {
			error = "incomplete SOCKS5 UDP relay host";
			return false;
		}
		unsigned int n = reply[0];
		if (!n || n > 255 || !SocketReceiveAll(m->controlSocket, reply, n + 2)) {
			error = "invalid SOCKS5 UDP relay host";
			return false;
		}
		std::string host((const char*)reply, n);
		if (!NetResolve(host, m->relay.sin_addr, error))
			return false;
		m->relay.sin_port = htons((uint16_t)((reply[n] << 8) | reply[n + 1]));
	} else {
		error = "SOCKS5 returned an unsupported IPv6 UDP relay address";
		return false;
	}
	if (m->relay.sin_addr.s_addr == INADDR_ANY)
		m->relay.sin_addr = proxyAddress;
	if (!m->relay.sin_port) {
		error = "SOCKS5 returned an invalid UDP relay port";
		return false;
	}
	m->proxyEnabled = true;
	Log("Stream SOCKS5 UDP relay at %u.%u.%u.%u:%u",
		AddressByte(m->relay.sin_addr, 0), AddressByte(m->relay.sin_addr, 1),
		AddressByte(m->relay.sin_addr, 2), AddressByte(m->relay.sin_addr, 3), ntohs(m->relay.sin_port));
	return true;
}

bool SendTo(Media* m, const unsigned char* data, size_t length, const sockaddr_in& to) {
	if (!m->proxyEnabled) {
		if (sendto(m->socket, (const char*)data, (int)length, 0, (const sockaddr*)&to, sizeof(to)) == SOCKET_ERROR) {
			Fail(m, "UDP send failed");
			return false;
		}
		return true;
	}
	if (length > 4000) {
		Fail(m, "WebRTC datagram is too large for SOCKS5 UDP");
		return false;
	}
	std::vector<unsigned char> packet(length + 10);
	packet[0] = packet[1] = packet[2] = 0;    // RSV, FRAG
	packet[3] = 1;                            // IPv4 destination
	memcpy(&packet[4], &to.sin_addr, 4);
	Put16(&packet[8], ntohs(to.sin_port));
	memcpy(&packet[10], data, length);
	int sent = sendto(m->socket, (const char*)packet.data(), (int)packet.size(), 0,
		(const sockaddr*)&m->relay, sizeof(m->relay));
	if (sent != (int)packet.size()) {
		Fail(m, "SOCKS5 UDP relay send failed");
		return false;
	}
	return true;
}

// ---- STUN ----

uint32_t Crc32(const unsigned char* data, size_t length) {
	static uint32_t table[256];
	static bool ready = false;
	if (!ready) {
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t c = i;
			for (int k = 0; k < 8; k++)
				c = c & 1 ? 0xEDB88320 ^ (c >> 1) : c >> 1;
			table[i] = c;
		}
		ready = true;
	}
	uint32_t crc = 0xFFFFFFFF;
	for (size_t i = 0; i < length; i++)
		crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
	return crc ^ 0xFFFFFFFF;
}

size_t StunAttribute(unsigned char* p, size_t at, unsigned int type, const void* data, size_t length) {
	Put16(p + at, type);
	Put16(p + at + 2, (unsigned int)length);
	memcpy(p + at + 4, data, length);
	size_t padded = (length + 3) & ~3;
	memset(p + at + 4 + length, 0, padded - length);
	return at + 4 + padded;
}

size_t StunHeader(unsigned char* p, unsigned int type, const unsigned char transaction[12]) {
	Put16(p, type);
	Put16(p + 2, 0);
	Put32(p + 4, STUN_MAGIC);
	memcpy(p + 8, transaction, 12);
	return 20;
}

// Adds MESSAGE-INTEGRITY (HMAC-SHA1 with the short-term password) and FINGERPRINT
size_t StunFinish(unsigned char* p, size_t at, const std::string& password) {
	unsigned char mac[20];
	Put16(p + 2, (unsigned int)(at - 20 + 24));
	mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA1), (const unsigned char*)password.data(), password.size(), p, at, mac);
	at = StunAttribute(p, at, 0x0008, mac, 20);
	Put16(p + 2, (unsigned int)(at - 20 + 8));
	unsigned char crc[4];
	Put32(crc, Crc32(p, at) ^ 0x5354554E);
	return StunAttribute(p, at, 0x8028, crc, 4);
}

void SendCheck(Media* m) {
	unsigned char* transaction = m->transactions[m->nextTransaction];
	m->transactionSent[m->nextTransaction] = Ms();
	m->nextTransaction = (m->nextTransaction + 1) % 8;
	RandomBytes(transaction, 12);
	unsigned char p[256];
	size_t at = StunHeader(p, 0x0001, transaction);
	std::string username = m->remoteUfrag + ":" + m->ufrag;
	at = StunAttribute(p, at, 0x0006, username.data(), username.size());
	unsigned char priority[4];
	Put32(priority, 0x6EFFFFFF);    // peer reflexive, the server learns our NAT address from this check
	at = StunAttribute(p, at, 0x0024, priority, 4);
	at = StunAttribute(p, at, 0x802A, m->tieBreaker, 8);    // ICE-CONTROLLING
	at = StunAttribute(p, at, 0x0025, "", 0);               // USE-CANDIDATE
	at = StunFinish(p, at, m->remotePwd);
	SendTo(m, p, at, m->target);
	m->lastCheck = Ms();
	m->checksSent++;
}

void HandleStun(Media* m, const unsigned char* p, size_t length, const sockaddr_in& from) {
	if (length < 20 || Get32(p + 4) != STUN_MAGIC)
		return;
	unsigned int type = Get16(p);
	if (type == 0x0101 || type == 0x0111) {
		bool ours = false;
		for (int i = 0; i < 8; i++)
			if (memcmp(m->transactions[i], p + 8, 12) == 0) {
				ours = true;
				m->stats.rttMs = Ms() - m->transactionSent[i];
			}
		if (!ours)
			return;
		size_t at = 20;
		unsigned int code = 0;
		IN_ADDR mapped;
		mapped.s_addr = 0;
		unsigned int mappedPort = 0;
		while (at + 4 <= length) {
			unsigned int attr = Get16(p + at), attrLength = Get16(p + at + 2);
			const unsigned char* value = p + at + 4;
			if (at + 4 + attrLength > length)
				break;
			if (attr == 0x0020 && attrLength >= 8 && value[1] == 1) {
				mappedPort = Get16(value + 2) ^ (STUN_MAGIC >> 16);
				uint32_t ip = Get32(value + 4) ^ STUN_MAGIC;
				mapped.s_addr = htonl(ip);
			} else if (attr == 0x0009 && attrLength >= 4) {
				code = (value[2] & 7) * 100 + value[3];
			}
			at += 4 + ((attrLength + 3) & ~3);
		}
		if (type == 0x0111) {
			char text[64];
			_snprintf(text, sizeof(text), "the server rejected the ICE check (STUN error %u)", code);
			text[sizeof(text) - 1] = 0;
			Fail(m, text);
			return;
		}
		if (!m->iceConnected) {
			m->iceConnected = true;
			// The address that answered is the one the stream uses: checks can go to several in turn (gfn.cpp), and an
			// answer to an earlier one can arrive after the target moved on
			m->target = from;
			Log("ICE connected after %u checks, %u ms, the server sees us at %u.%u.%u.%u:%u", m->checksSent, Ms() - m->iceStart,
				AddressByte(mapped, 0), AddressByte(mapped, 1), AddressByte(mapped, 2),
				AddressByte(mapped, 3), mappedPort);
		}
	} else if (type == 0x0001) {
		// A check from the server, answer it so either side's checks work
		unsigned char reply[256];
		size_t at = StunHeader(reply, 0x0101, p + 8);
		unsigned char address[8];
		address[0] = 0;
		address[1] = 1;
		Put16(address + 2, ntohs(from.sin_port) ^ (STUN_MAGIC >> 16));
		const unsigned char* ip = (const unsigned char*)&from.sin_addr;
		Put32(address + 4, Get32(ip) ^ STUN_MAGIC);
		at = StunAttribute(reply, at, 0x0020, address, 8);
		at = StunFinish(reply, at, m->pwd);
		SendTo(m, reply, at, from);
	}
}

// ---- DTLS ----

void TimerSet(void* context, uint32_t intermediateMs, uint32_t finalMs) {
	Timer* t = (Timer*)context;
	t->start = Ms();
	t->intermediateMs = intermediateMs;
	t->finalMs = finalMs;
}

int TimerGet(void* context) {
	Timer* t = (Timer*)context;
	if (!t->finalMs)
		return -1;
	DWORD elapsed = Ms() - t->start;
	if (elapsed >= t->finalMs)
		return 2;
	if (elapsed >= t->intermediateMs)
		return 1;
	return 0;
}

int DtlsSend(void* context, const unsigned char* data, size_t length) {
	Media* m = (Media*)context;
	return SendTo(m, data, length, m->target) ? (int)length : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

int DtlsReceive(void* context, unsigned char* buffer, size_t length) {
	Media* m = (Media*)context;
	if (m->dtlsQueue.empty())
		return MBEDTLS_ERR_SSL_WANT_READ;
	std::string& packet = m->dtlsQueue.front();
	size_t n = packet.size() < length ? packet.size() : length;
	memcpy(buffer, packet.data(), n);
	m->dtlsQueue.pop_front();
	return (int)n;
}

#if defined(XENONNOW_XSDK)
void ExportKeys(void* context, mbedtls_ssl_key_export_type type, const unsigned char* secret,
	size_t secretLength, const unsigned char clientRandom[32], const unsigned char serverRandom[32],
	mbedtls_tls_prf_types prfType) {
	Media* m = (Media*)context;
	if (type != MBEDTLS_SSL_KEY_EXPORT_TLS12_MASTER_SECRET || secretLength != sizeof(m->master))
		return;
	memcpy(m->master, secret, sizeof(m->master));
	memcpy(m->clientRandom, clientRandom, sizeof(m->clientRandom));
	memcpy(m->serverRandom, serverRandom, sizeof(m->serverRandom));
	m->prfType = prfType;
	m->keysExported = true;
}
#else
int ExportKeys(void* context, const unsigned char* master, const unsigned char*, size_t, size_t, size_t,
	const unsigned char clientRandom[32], const unsigned char serverRandom[32], mbedtls_tls_prf_types prfType) {
	Media* m = (Media*)context;
	memcpy(m->master, master, sizeof(m->master));
	memcpy(m->clientRandom, clientRandom, sizeof(m->clientRandom));
	memcpy(m->serverRandom, serverRandom, sizeof(m->serverRandom));
	m->prfType = prfType;
	m->keysExported = true;
	return 0;
}
#endif

// The SRTP key derivation function, AES-CM PRF with key derivation rate 0 (RFC 3711 4.3)
void SrtpDerive(const unsigned char masterKey[16], const unsigned char masterSalt[14], unsigned char label, unsigned char* out,
	size_t length) {
	unsigned char iv[16], stream[16];
	memset(iv, 0, sizeof(iv));
	memcpy(iv, masterSalt, 14);
	iv[7] ^= label;
	mbedtls_aes_context aes;
	mbedtls_aes_init(&aes);
	mbedtls_aes_setkey_enc(&aes, masterKey, 128);
	memset(out, 0, length);
	size_t offset = 0;
	mbedtls_aes_crypt_ctr(&aes, length, &offset, iv, stream, out, out);
	mbedtls_aes_free(&aes);
}

void SrtpSetup(SrtpKeys& k, const unsigned char masterKey[16], const unsigned char masterSalt[14], size_t tagLength) {
	unsigned char sessionKey[16], authKey[20];
	SrtpDerive(masterKey, masterSalt, 0, sessionKey, 16);
	SrtpDerive(masterKey, masterSalt, 1, authKey, 20);
	SrtpDerive(masterKey, masterSalt, 2, k.salt, 14);
	mbedtls_aes_init(&k.aes);
	mbedtls_aes_setkey_enc(&k.aes, sessionKey, 128);
	mbedtls_md_init(&k.hmac);
	mbedtls_md_setup(&k.hmac, mbedtls_md_info_from_type(MBEDTLS_MD_SHA1), 1);
	mbedtls_md_hmac_starts(&k.hmac, authKey, 20);
	k.tagLength = tagLength;
}

void SrtcpSetup(SrtpKeys& k, const unsigned char masterKey[16], const unsigned char masterSalt[14]) {
	unsigned char sessionKey[16], authKey[20];
	SrtpDerive(masterKey, masterSalt, 3, sessionKey, 16);
	SrtpDerive(masterKey, masterSalt, 4, authKey, 20);
	SrtpDerive(masterKey, masterSalt, 5, k.salt, 14);
	mbedtls_aes_init(&k.aes);
	mbedtls_aes_setkey_enc(&k.aes, sessionKey, 128);
	mbedtls_md_init(&k.hmac);
	mbedtls_md_setup(&k.hmac, mbedtls_md_info_from_type(MBEDTLS_MD_SHA1), 1);
	mbedtls_md_hmac_starts(&k.hmac, authKey, 20);
	k.tagLength = 10;    // SRTCP keeps the 80-bit tag in both profiles (RFC 5764 4.1.2)
}

void SctpToDtls(void* context, const unsigned char* data, size_t length) {
	Media* m = (Media*)context;
	mbedtls_ssl_write(&m->ssl, data, length);
}

void OnChannelMessage(void* context, int stream, const std::string& label, const unsigned char* data, size_t length) {
	Media* m = (Media*)context;
	if (stream == m->inputStream) {
		if (m->input && InputHandshake(*m->input, data, length)) {
			m->inputReady = true;
			Log("Input channel ready, protocol v%d", m->input->version);
		}
		return;
	}
	if (label == "control_channel") {
		Log("Control: %.100s", std::string((const char*)data, length).c_str());
		return;
	}
	Log("Data channel \"%s\": %u bytes", label.c_str(), (unsigned)length);
}

#if defined(XENONNOW_XSDK)
#define XENONNOW_SRTP_PROFILE(info) ((info).private_chosen_dtls_srtp_profile)
#else
#define XENONNOW_SRTP_PROFILE(info) ((info).chosen_dtls_srtp_profile)
#endif

void OnHandshakeDone(Media* m) {
	const mbedtls_x509_crt* peer = mbedtls_ssl_get_peer_cert(&m->ssl);
	if (!peer) {
		Fail(m, "the server sent no DTLS certificate");
		return;
	}
	std::string seen = FingerprintOf(peer->raw.p, peer->raw.len);
	if (_stricmp(seen.c_str(), m->remoteFingerprint.c_str()) != 0) {
		Fail(m, "the server's DTLS certificate doesn't match the offer's fingerprint");
		return;
	}
	mbedtls_dtls_srtp_info srtp;
	mbedtls_ssl_get_dtls_srtp_negotiation_result(&m->ssl, &srtp);
	size_t tagLength;
	if (XENONNOW_SRTP_PROFILE(srtp) == MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80)
		tagLength = 10;
	else if (XENONNOW_SRTP_PROFILE(srtp) == MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_32)
		tagLength = 4;
	else {
		Fail(m, "the server didn't agree to an SRTP profile");
		return;
	}
	if (!m->keysExported) {
		Fail(m, "mbedTLS didn't hand over the DTLS keys");
		return;
	}
	unsigned char random[64], keys[60];
	memcpy(random, m->clientRandom, 32);
	memcpy(random + 32, m->serverRandom, 32);
	int result = mbedtls_ssl_tls_prf(m->prfType, m->master, 48, "EXTRACTOR-dtls_srtp", random, 64, keys, 60);
	if (result) {
		Fail(m, "deriving the SRTP keys failed: " + TlsError(result));
		return;
	}
	// client key, server key, client salt, server salt. We're the DTLS client, the server's keys decrypt what it sends.
	SrtpSetup(m->in, keys + 16, keys + 46, tagLength);
	SrtcpSetup(m->rtcpOut, keys, keys + 32);
	m->srtpReady = true;
	m->dtlsConnected = true;
	Log("DTLS connected in %u ms: %s, SRTP %s, certificate fingerprint verified", Ms() - m->dtlsStart,
		mbedtls_ssl_get_ciphersuite(&m->ssl), tagLength == 10 ? "AES128_CM_HMAC_SHA1_80" : "AES128_CM_HMAC_SHA1_32");
	m->sctp = SctpCreate(SctpToDtls, OnChannelMessage, m);
	SctpStart(m->sctp);
}

void DriveDtls(Media* m) {
	if (!m->dtlsStarted) {
		m->dtlsStarted = true;
		m->dtlsStart = Ms();
		Log("DTLS handshake starting");
	}
	if (!m->dtlsConnected) {
		int result = mbedtls_ssl_handshake(&m->ssl);
		if (result == 0)
			OnHandshakeDone(m);
		else if (result != MBEDTLS_ERR_SSL_WANT_READ && result != MBEDTLS_ERR_SSL_WANT_WRITE)
			Fail(m, "DTLS handshake failed: " + TlsError(result));
		else if (Ms() - m->dtlsStart > DTLS_TIMEOUT_MS)
			Fail(m, "the DTLS handshake timed out");
		return;
	}
	// After the handshake DTLS carries the SCTP data channel, read it so alerts are seen
	unsigned char buffer[1500];
	while (!m->dtlsQueue.empty()) {
		int result = mbedtls_ssl_read(&m->ssl, buffer, sizeof(buffer));
		if (result > 0) {
			m->dataChannelBytes += result;
			if (m->sctp)
				SctpReceive(m->sctp, buffer, (size_t)result);
		}
		else if (result == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || result == 0) {
			Fail(m, "the server closed DTLS");
			return;
		} else if (result != MBEDTLS_ERR_SSL_WANT_READ)
			break;
	}
}

// ---- SRTP and H.264 ----

void CountNal(Media* m, const unsigned char* nal, size_t length) {
	unsigned int type = nal[0] & 0x1F;
	if (type == 7) {
		m->stats.sps++;
		if (!m->spsLogged && length >= 4) {
			m->spsLogged = true;
			Log("First SPS: profile %u, constraints 0x%02X, level %u", nal[1], nal[2], nal[3]);
		}
	} else if (type == 8) {
		m->stats.pps++;
	} else if (type == 5) {
		m->stats.idr++;
	}
}

void AnalyzeVideo(Media* m, const unsigned char* payload, size_t length) {
	if (!length)
		return;
	unsigned int type = payload[0] & 0x1F;
	if (type >= 1 && type <= 23) {
		CountNal(m, payload, length);
	} else if (type == 24) {
		size_t at = 1;
		while (at + 2 < length) {
			size_t size = Get16(payload + at);
			if (at + 2 + size > length || !size)
				break;
			CountNal(m, payload + at + 2, size);
			at += 2 + size;
		}
	} else if (type == 28 && length >= 2 && (payload[1] & 0x80)) {
		unsigned char nal[4];
		nal[0] = (payload[0] & 0xE0) | (payload[1] & 0x1F);
		memcpy(nal + 1, payload + 2, length >= 5 ? 3 : 0);
		CountNal(m, nal, length >= 5 ? 4 : 1);
	}
}

// ---- RTCP feedback (RFC 3550 receiver reports, RFC 4585 NACK and PLI), sent as SRTCP ----

void SendRtcp(Media* m, unsigned char* p, size_t length) {
	if (!m->srtpReady)
		return;
	uint32_t index = m->rtcpIndex++ & 0x7FFFFFFF;
	unsigned char iv[16], stream[16];
	memcpy(iv, m->rtcpOut.salt, 14);
	iv[14] = iv[15] = 0;
	for (int i = 0; i < 4; i++)
		iv[4 + i] ^= p[4 + i];
	iv[10] ^= (unsigned char)(index >> 24);
	iv[11] ^= (unsigned char)(index >> 16);
	iv[12] ^= (unsigned char)(index >> 8);
	iv[13] ^= (unsigned char)index;
	size_t offset = 0;
	mbedtls_aes_crypt_ctr(&m->rtcpOut.aes, length - 8, &offset, iv, stream, p + 8, p + 8);
	Put32(p + length, 0x80000000 | index);    // E flag: encrypted
	length += 4;
	unsigned char mac[20];
	mbedtls_md_hmac_reset(&m->rtcpOut.hmac);
	mbedtls_md_hmac_update(&m->rtcpOut.hmac, p, length);
	mbedtls_md_hmac_finish(&m->rtcpOut.hmac, mac);
	memcpy(p + length, mac, 10);
	SendTo(m, p, length + 10, m->target);
}

// A receiver report for the video stream, the start of every compound packet
size_t ReceiverReport(Media* m, unsigned char* p) {
	uint32_t extended = m->cycles + m->highestSeq;
	uint32_t expected = extended - m->baseSeq + 1;
	int32_t lost = (int32_t)(expected - m->received);
	if (lost < 0)
		lost = 0;
	uint32_t expectedInterval = expected - m->lastExpected;
	uint32_t receivedInterval = m->received - m->lastReceived;
	m->lastExpected = expected;
	m->lastReceived = m->received;
	unsigned int fraction = 0;
	if (expectedInterval && receivedInterval < expectedInterval)
		fraction = ((expectedInterval - receivedInterval) << 8) / expectedInterval;
	p[0] = 0x81;
	p[1] = 201;
	Put16(p + 2, 7);
	Put32(p + 4, m->ownSsrc);
	Put32(p + 8, m->videoSsrc);
	Put32(p + 12, ((uint32_t)fraction << 24) | ((uint32_t)lost & 0xFFFFFF));
	Put32(p + 16, extended);
	Put32(p + 20, 0);    // jitter
	Put32(p + 24, 0);    // last SR
	Put32(p + 28, 0);    // delay since last SR
	return 32;
}

void SendFeedback(Media* m, bool pli) {
	if (!m->videoStarted)
		return;
	unsigned char p[512];
	size_t at = ReceiverReport(m, p);
	DWORD now = Ms();
	// Generic NACK: a packet id and a bitmask of the 16 after it
	size_t nackStart = at, entries = 0;
	at += 12;
	for (size_t i = 0; i < m->missing.size() && entries < 60; ) {
		Missing& first = m->missing[i];
		if (now - first.lastNack < (DWORD)NACK_RETRY_MS || first.tries >= NACK_TRIES) {
			i++;
			continue;
		}
		uint16_t pid = first.seq;
		unsigned int mask = 0;
		first.lastNack = now;
		first.tries++;
		size_t j = i + 1;
		for (; j < m->missing.size(); j++) {
			uint16_t delta = (uint16_t)(m->missing[j].seq - pid);
			if (delta == 0 || delta > 16)
				break;
			if (now - m->missing[j].lastNack >= (DWORD)NACK_RETRY_MS && m->missing[j].tries < NACK_TRIES) {
				mask |= 1u << (delta - 1);
				m->missing[j].lastNack = now;
				m->missing[j].tries++;
			}
		}
		Put16(p + at, pid);
		Put16(p + at + 2, mask);
		at += 4;
		entries++;
		m->stats.nacks++;
		i = j;
	}
	if (entries) {
		p[nackStart] = 0x81;    // FMT 1, generic NACK
		p[nackStart + 1] = 205;
		Put16(p + nackStart + 2, (unsigned int)(2 + entries));
		Put32(p + nackStart + 4, m->ownSsrc);
		Put32(p + nackStart + 8, m->videoSsrc);
	} else {
		at = nackStart;
	}
	if (pli) {
		p[at] = 0x81;    // FMT 1, picture loss indication
		p[at + 1] = 206;
		Put16(p + at + 2, 2);
		Put32(p + at + 4, m->ownSsrc);
		Put32(p + at + 8, m->videoSsrc);
		at += 12;
		m->stats.plis++;
	}
	SendRtcp(m, p, at);
	m->lastReport = now;
}

// Microseconds from the CPU's time base, for arrival times
uint64_t NowUs() {
	#if defined(XENONNOW_XSDK)
	return XenonNowXsdk::MonotonicMicroseconds();
	#else
	static LARGE_INTEGER frequency;
	if (!frequency.QuadPart)
		QueryPerformanceFrequency(&frequency);
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	return (uint64_t)(now.QuadPart / frequency.QuadPart) * 1000000 +
		(uint64_t)(now.QuadPart % frequency.QuadPart) * 1000000 / frequency.QuadPart;
	#endif
}

// The transport-wide sequence number from a one-byte header extension block (RFC 8285), -1 without one
int TransportSeq(Media* m, const unsigned char* p, size_t length) {
	if (!m->twccId || !(p[0] & 0x10))
		return -1;
	size_t start = 12 + 4 * (p[0] & 0x0F);
	if (start + 4 > length || Get16(p + start) != 0xBEDE)
		return -1;
	size_t at = start + 4, end = at + 4 * Get16(p + start + 2);
	if (end > length)
		return -1;
	while (at < end) {
		unsigned int id = p[at] >> 4, size = (p[at] & 0x0F) + 1;
		if (id == 0) {
			at++;
			continue;
		}
		if (id == 15 || at + 1 + size > end)
			break;
		if ((int)id == m->twccId && size == 2)
			return (int)Get16(p + at + 1);
		at += 1 + size;
	}
	return -1;
}

// Transport-wide congestion control feedback (draft-holmer-rmcat-transport-wide-cc-extensions-01): which packets
// arrived and when, as deltas of 250 us
void SendTransportFeedback(Media* m) {
	m->lastTwcc = Ms();
	if (m->arrivals.empty())
		return;
	if (!m->twccStarted) {
		m->twccStarted = true;
		m->twccNext = m->arrivals[0].seq;
		for (size_t i = 1; i < m->arrivals.size(); i++)
			if ((int16_t)(m->arrivals[i].seq - m->twccNext) < 0)
				m->twccNext = m->arrivals[i].seq;
	}
	int count = 0;
	for (size_t i = 0; i < m->arrivals.size(); i++) {
		int offset = (int16_t)(m->arrivals[i].seq - m->twccNext);
		if (offset >= 0 && offset < TWCC_MAX_PACKETS && offset + 1 > count)
			count = offset + 1;
	}
	if (!count) {
		m->arrivals.clear();
		return;
	}
	std::vector<uint64_t> times(count, 0);
	std::vector<bool> got(count, false);
	for (size_t i = 0; i < m->arrivals.size(); i++) {
		int offset = (int16_t)(m->arrivals[i].seq - m->twccNext);
		if (offset >= 0 && offset < count && !got[offset]) {
			got[offset] = true;
			times[offset] = m->arrivals[i].us;
		}
	}
	m->arrivals.clear();

	int first = 0;
	while (!got[first])
		first++;
	uint64_t reference = times[first] / 64000;
	uint64_t previous = reference * 64000;

	std::vector<unsigned char> symbols(count, 0);
	std::vector<unsigned char> deltas;
	for (int i = 0; i < count; i++) {
		if (!got[i])
			continue;
		int64_t ticks = ((int64_t)times[i] - (int64_t)previous) / 250;
		if (ticks >= 0 && ticks <= 255) {
			symbols[i] = 1;
			deltas.push_back((unsigned char)ticks);
		} else {
			if (ticks > 32767) ticks = 32767;
			if (ticks < -32768) ticks = -32768;
			symbols[i] = 2;
			deltas.push_back((unsigned char)((uint16_t)ticks >> 8));
			deltas.push_back((unsigned char)ticks);
		}
		previous += ticks * 250;
	}

	static unsigned char p[4096];
	size_t at = 20;
	// Two-bit status vector chunks, seven packets each
	for (int i = 0; i < count; i += 7) {
		unsigned int chunk = 0xC000;
		for (int k = 0; k < 7 && i + k < count; k++)
			chunk |= symbols[i + k] << (12 - 2 * k);
		Put16(p + at, chunk);
		at += 2;
	}
	memcpy(p + at, &deltas[0], deltas.size());
	at += deltas.size();
	while (at % 4)
		p[at++] = 0;
	p[0] = 0x8F;    // FMT 15
	p[1] = 205;
	Put16(p + 2, (unsigned int)(at / 4 - 1));
	Put32(p + 4, m->ownSsrc);
	Put32(p + 8, m->videoSsrc);
	Put16(p + 12, m->twccNext);
	Put16(p + 14, (unsigned int)count);
	Put32(p + 16, ((uint32_t)(reference & 0xFFFFFF) << 8) | m->twccCount++);
	SendRtcp(m, p, at);
	m->twccNext = (uint16_t)(m->twccNext + count);
	m->stats.twccReports++;
}

void Deliver(Media* m, Slot& slot) {
	if (m->videoSink)
		m->videoSink(m->videoContext, slot.data, slot.length, slot.seq, slot.timestamp, slot.marker);
	slot.used = false;
}

// Takes a decrypted video payload (from the stream or unwrapped from RTX) into the reorder buffer
void ReceiveVideo(Media* m, const unsigned char* payload, size_t length, uint16_t seq, uint32_t timestamp, bool marker,
	bool retransmitted) {
	if (length > sizeof(m->slots[0].data))
		return;
	if (!m->videoStarted) {
		m->videoStarted = true;
		m->deliverSeq = m->highestSeq = seq;
		m->baseSeq = seq;
	}
	int16_t ahead = (int16_t)(seq - m->deliverSeq);
	if (ahead < 0)
		return;    // already delivered or given up on
	if (ahead >= REORDER_SLOTS) {
		// Far ahead, start over from here
		for (int i = 0; i < REORDER_SLOTS; i++)
			m->slots[i].used = false;
		m->missing.clear();
		m->deliverSeq = m->highestSeq = seq;
	}
	Slot& slot = m->slots[seq % REORDER_SLOTS];
	if (slot.used && slot.seq == seq)
		return;    // duplicate
	slot.used = true;
	slot.seq = seq;
	slot.timestamp = timestamp;
	slot.marker = marker;
	slot.length = (uint16_t)length;
	memcpy(slot.data, payload, length);
	m->received++;
	if (retransmitted) {
		m->stats.recovered++;
		for (size_t i = 0; i < m->missing.size(); i++)
			if (m->missing[i].seq == seq) {
				DWORD took = Ms() - m->missing[i].detected;
				if (took > m->peaks.recoverMs)
					m->peaks.recoverMs = took;
				m->missing.erase(m->missing.begin() + i);
				break;
			}
	}
	int16_t beyond = (int16_t)(seq - m->highestSeq);
	if (beyond > 0) {
		unsigned int gapLength = 0;
		for (uint16_t s = (uint16_t)(m->highestSeq + 1); s != seq; s++) {
			Missing gap;
			gap.seq = s;
			gap.lastNack = 0;
			gap.detected = Ms();
			gap.tries = 0;
			m->missing.push_back(gap);
			gapLength++;
		}
		if (gapLength) {
			m->peaks.gaps++;
			if (gapLength > m->peaks.longestGap)
				m->peaks.longestGap = gapLength;
		}
		if (seq < m->highestSeq)
			m->cycles += 65536;
		m->highestSeq = seq;
	} else if (!retransmitted) {
		// Arrived late by itself
		for (size_t i = 0; i < m->missing.size(); i++)
			if (m->missing[i].seq == seq) {
				m->missing.erase(m->missing.begin() + i);
				break;
			}
	}
}

// Hands on packets in order, skips a gap once it has waited too long for it
void DeliverVideo(Media* m) {
	if (!m->videoStarted)
		return;
	DWORD now = Ms();
	while (true) {
		Slot& slot = m->slots[m->deliverSeq % REORDER_SLOTS];
		if (slot.used && slot.seq == m->deliverSeq) {
			Deliver(m, slot);
			m->deliverSeq++;
			m->stalledSince = 0;
			continue;
		}
		if (m->deliverSeq == (uint16_t)(m->highestSeq + 1))
			break;    // nothing after it yet
		if (!m->stalledSince)
			m->stalledSince = now;
		if (now - m->stalledSince < (DWORD)GIVE_UP_MS)
			break;
		// Waited long enough: give up on the whole gap, up to the next packet that's here
		unsigned int skipped = 0;
		while (!(m->slots[m->deliverSeq % REORDER_SLOTS].used && m->slots[m->deliverSeq % REORDER_SLOTS].seq == m->deliverSeq) &&
			m->deliverSeq != (uint16_t)(m->highestSeq + 1)) {
			m->stats.unrecovered++;
			m->deliverSeq++;
			skipped++;
		}
		m->peaks.givenUp++;
		if (skipped > m->peaks.longestGivenUp)
			m->peaks.longestGivenUp = skipped;
		while (!m->missing.empty() && (int16_t)(m->missing.front().seq - m->deliverSeq) < 0)
			m->missing.pop_front();
		m->stalledSince = 0;
	}
}

void HandleRtp(Media* m, unsigned char* p, size_t length) {
	m->stats.packets++;
	m->stats.bytes += (unsigned int)length;
	if ((p[1] & 0x7F) >= 64 && (p[1] & 0x7F) <= 95) {
		m->stats.rtcp++;
		return;
	}
	if (!m->srtpReady || length < 12 + m->in.tagLength)
		return;
	size_t header = 12 + 4 * (p[0] & 0x0F);
	if (p[0] & 0x10) {
		if (header + 4 > length)
			return;
		header += 4 + 4 * Get16(p + header + 2);
	}
	size_t end = length - m->in.tagLength;
	if (header > end)
		return;
	unsigned int pt = p[1] & 0x7F;
	uint16_t seq = (uint16_t)Get16(p + 2);
	uint32_t ssrc = Get32(p + 8);

	SsrcState* state = nullptr;
	for (int i = 0; i < MAX_SSRCS && !state; i++)
		if (m->ssrcs[i].used && m->ssrcs[i].ssrc == ssrc)
			state = &m->ssrcs[i];
	for (int i = 0; i < MAX_SSRCS && !state; i++)
		if (!m->ssrcs[i].used) {
			state = &m->ssrcs[i];
			state->used = true;
			state->ssrc = ssrc;
			state->roc = 0;
			state->highestSeq = seq;
		}
	if (!state) {
		m->stats.unknownSsrc++;
		return;
	}
	// Guess the rollover counter from the highest sequence number so far (RFC 3711 appendix A)
	uint32_t roc = state->roc;
	if (state->highestSeq < 32768) {
		if (seq > state->highestSeq && seq - state->highestSeq > 32768)
			roc--;
	} else if (seq < state->highestSeq - 32768) {
		roc++;
	}

	unsigned char rocBytes[4], mac[20];
	Put32(rocBytes, roc);
	mbedtls_md_hmac_reset(&m->in.hmac);
	mbedtls_md_hmac_update(&m->in.hmac, p, end);
	mbedtls_md_hmac_update(&m->in.hmac, rocBytes, 4);
	mbedtls_md_hmac_finish(&m->in.hmac, mac);
	if (memcmp(mac, p + end, m->in.tagLength) != 0) {
		m->stats.authFailures++;
		return;
	}
	int transportSeq = TransportSeq(m, p, length);
	if (transportSeq >= 0 && m->arrivals.size() < 4 * TWCC_MAX_PACKETS) {
		Arrival arrival;
		arrival.seq = (uint16_t)transportSeq;
		arrival.us = NowUs();
		m->arrivals.push_back(arrival);
	}
	if (roc == state->roc + 1) {
		state->roc = roc;
		state->highestSeq = seq;
	} else if (roc == state->roc && seq > state->highestSeq) {
		state->highestSeq = seq;
	}

	unsigned char iv[16], stream[16];
	memcpy(iv, m->in.salt, 14);
	iv[14] = iv[15] = 0;
	for (int i = 0; i < 4; i++)
		iv[4 + i] ^= p[8 + i];
	iv[8] ^= (unsigned char)(roc >> 24);
	iv[9] ^= (unsigned char)(roc >> 16);
	iv[10] ^= (unsigned char)(roc >> 8);
	iv[11] ^= (unsigned char)roc;
	iv[12] ^= (unsigned char)(seq >> 8);
	iv[13] ^= (unsigned char)seq;
	size_t offset = 0;
	mbedtls_aes_crypt_ctr(&m->in.aes, end - header, &offset, iv, stream, p + header, p + header);

	if ((int)pt == m->videoPt) {
		m->stats.videoPackets++;
		if (p[1] & 0x80)
			m->stats.frames++;
		AnalyzeVideo(m, p + header, end - header);
		m->videoSsrc = ssrc;
		ReceiveVideo(m, p + header, end - header, seq, Get32(p + 4), (p[1] & 0x80) != 0, false);
	} else if ((int)pt == m->rtxPt) {
		// RFC 4588: the original sequence number, then the original payload
		m->stats.rtxPackets++;
		if (end - header > 2)
			ReceiveVideo(m, p + header + 2, end - header - 2, (uint16_t)Get16(p + header), Get32(p + 4), (p[1] & 0x80) != 0,
				true);
	} else if ((int)pt == m->audioPt) {
		m->stats.audioPackets++;
		if (m->audioSink)
			m->audioSink(m->audioContext, p + header, end - header, seq);
	} else {
		m->stats.otherPackets++;
	}
}

void HandlePacket(Media* m, unsigned char* p, size_t length, const sockaddr_in& from) {
	if (!length)
		return;
	if (p[0] <= 3)
		HandleStun(m, p, length, from);
	else if (p[0] >= 20 && p[0] <= 63) {
		if (m->dtlsQueue.size() < 64)
			m->dtlsQueue.push_back(std::string((const char*)p, length));
	} else if (p[0] >= 128 && p[0] <= 191)
		HandleRtp(m, p, length);
}

bool CreateCertificate(Media* m, std::string& error) {
	void* rng = TlsRandomContext();
	mbedtls_pk_init(&m->key);
	mbedtls_x509_crt_init(&m->cert);
	int result = mbedtls_pk_setup(&m->key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
	if (!result)
		result = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(m->key), mbedtls_ctr_drbg_random, rng);
	if (result) {
		error = "generating the DTLS key failed: " + TlsError(result);
		return false;
	}
	mbedtls_x509write_cert writer;
	mbedtls_x509write_crt_init(&writer);
	mbedtls_x509write_crt_set_version(&writer, MBEDTLS_X509_CRT_VERSION_3);
	mbedtls_x509write_crt_set_md_alg(&writer, MBEDTLS_MD_SHA256);
	mbedtls_x509write_crt_set_subject_key(&writer, &m->key);
	mbedtls_x509write_crt_set_issuer_key(&writer, &m->key);
	mbedtls_mpi serial;
	mbedtls_mpi_init(&serial);
	unsigned char serialBytes[8];
	RandomBytes(serialBytes, sizeof(serialBytes));
	serialBytes[0] &= 0x7F;
	mbedtls_mpi_read_binary(&serial, serialBytes, sizeof(serialBytes));
	unsigned char der[1024];
	result = mbedtls_x509write_crt_set_subject_name(&writer, "CN=XenonNow");
	if (!result) result = mbedtls_x509write_crt_set_issuer_name(&writer, "CN=XenonNow");
	if (!result) result = mbedtls_x509write_crt_set_serial(&writer, &serial);
	if (!result) result = mbedtls_x509write_crt_set_validity(&writer, "20250101000000", "20450101000000");
	if (!result) result = mbedtls_x509write_crt_der(&writer, der, sizeof(der), mbedtls_ctr_drbg_random, rng);
	int length = result;
	if (length > 0)
		result = mbedtls_x509_crt_parse_der(&m->cert, der + sizeof(der) - length, length);
	mbedtls_mpi_free(&serial);
	mbedtls_x509write_crt_free(&writer);
	if (result < 0) {
		error = "creating the DTLS certificate failed: " + TlsError(result);
		return false;
	}
	m->fingerprint = FingerprintOf(der + sizeof(der) - length, length);
	return true;
}

}  // namespace

Media* MediaCreate(const std::string& streamProxy, std::string& error) {
	Media* m = new Media;
	m->socket = INVALID_SOCKET;
	m->controlSocket = INVALID_SOCKET;
	m->proxyEnabled = false;
	memset(&m->relay, 0, sizeof(m->relay));
	m->haveTarget = false;
	m->nextTransaction = 0;
	memset(m->transactions, 0, sizeof(m->transactions));
	m->lastCheck = m->iceStart = 0;
	m->checksSent = 0;
	m->iceConnected = false;
	m->keysExported = m->dtlsStarted = m->dtlsConnected = false;
	m->dtlsStart = 0;
	m->dataChannelBytes = 0;
	m->srtpReady = false;
	m->spsLogged = false;
	m->videoPt = m->rtxPt = m->audioPt = -1;
	m->videoSink = nullptr;
	m->videoContext = nullptr;
	m->audioSink = nullptr;
	m->audioContext = nullptr;
	m->slots = new Slot[REORDER_SLOTS];
	for (int i = 0; i < REORDER_SLOTS; i++)
		m->slots[i].used = false;
	m->videoStarted = false;
	m->deliverSeq = m->highestSeq = 0;
	m->stalledSince = 0;
	m->videoSsrc = 0;
	m->received = m->cycles = m->baseSeq = m->lastExpected = m->lastReceived = 0;
	RandomBytes(&m->ownSsrc, sizeof(m->ownSsrc));
	m->rtcpIndex = 0;
	m->lastPli = m->lastReport = 0;
	m->lastRead = 0;
	memset(&m->peaks, 0, sizeof(m->peaks));
	memset(m->transactionSent, 0, sizeof(m->transactionSent));
	m->sctp = nullptr;
	m->inputStream = m->partialStream = -1;
	m->inputReady = false;
	m->input = nullptr;
	m->twccId = 0;
	m->twccStarted = false;
	m->twccNext = 0;
	m->twccCount = 0;
	m->lastTwcc = 0;
	memset(m->ssrcs, 0, sizeof(m->ssrcs));
	memset(&m->stats, 0, sizeof(m->stats));
	memset(&m->timer, 0, sizeof(m->timer));
	RandomBytes(m->tieBreaker, sizeof(m->tieBreaker));
	m->ufrag = RandomToken(8);
	m->pwd = RandomToken(24);
	mbedtls_ssl_init(&m->ssl);
	mbedtls_ssl_config_init(&m->conf);

	DWORD start = Ms();
	if (!CreateCertificate(m, error)) {
		MediaDestroy(m);
		return nullptr;
	}
	Log("DTLS certificate generated in %u ms", Ms() - start);

	mbedtls_ssl_config* conf = &m->conf;
	int result = mbedtls_ssl_config_defaults(conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_DATAGRAM, MBEDTLS_SSL_PRESET_DEFAULT);
	if (result) {
		error = "DTLS config failed: " + TlsError(result);
		MediaDestroy(m);
		return nullptr;
	}
	// The server's certificate is self-signed, it's checked against the offer's fingerprint after the handshake
	mbedtls_ssl_conf_authmode(conf, MBEDTLS_SSL_VERIFY_NONE);
	mbedtls_ssl_conf_rng(conf, mbedtls_ctr_drbg_random, TlsRandomContext());
	mbedtls_ssl_conf_own_cert(conf, &m->cert, &m->key);
	static const mbedtls_ssl_srtp_profile profiles[] = { MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80,
		MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_32, MBEDTLS_TLS_SRTP_UNSET };
	mbedtls_ssl_conf_dtls_srtp_protection_profiles(conf, profiles);
	mbedtls_ssl_conf_handshake_timeout(conf, 500, 8000);
	result = mbedtls_ssl_setup(&m->ssl, conf);
	if (result) {
		error = "DTLS setup failed: " + TlsError(result);
		MediaDestroy(m);
		return nullptr;
	}
	#if defined(XENONNOW_XSDK)
	mbedtls_ssl_set_export_keys_cb(&m->ssl, ExportKeys, m);
	#else
	mbedtls_ssl_conf_export_keys_ext_cb(conf, ExportKeys, m);
	#endif
	mbedtls_ssl_set_bio(&m->ssl, m, DtlsSend, DtlsReceive, nullptr);
	mbedtls_ssl_set_timer_cb(&m->ssl, &m->timer, TimerSet, TimerGet);
	mbedtls_ssl_set_mtu(&m->ssl, 1200);

	Proxy proxy;
	IN_ADDR proxyAddress, bindAddress;
	bindAddress.s_addr = INADDR_ANY;
	if (!streamProxy.empty()) {
		if (!ProxyParse(streamProxy, proxy, error) || proxy.type != PROXY_SOCKS5) {
			if (error.empty()) error = "stream proxy requires a SOCKS5 address";
			MediaDestroy(m);
			return nullptr;
		}
		if (!SetupSocks5Udp(m, proxy, proxyAddress, bindAddress, error)) {
			MediaDestroy(m);
			return nullptr;
		}
	} else {
		m->socket = OpenSocket(SOCK_DGRAM, IPPROTO_UDP);
		if (m->socket == INVALID_SOCKET) {
			error = "the media socket couldn't be created";
			MediaDestroy(m);
			return nullptr;
		}
		// A video keyframe arrives as one burst, ask for room for several
		unsigned short random;
		RandomBytes(&random, sizeof(random));
		sockaddr_in local;
		memset(&local, 0, sizeof(local));
		local.sin_family = AF_INET;
		local.sin_addr.s_addr = INADDR_ANY;
		for (int attempt = 0; attempt < 20; attempt++) {
			m->localPort = 50000 + (random + attempt * 7) % 10000;
			local.sin_port = htons((uint16_t)m->localPort);
			if (bind(m->socket, (sockaddr*)&local, sizeof(local)) == 0)
				break;
			m->localPort = 0;
		}
		if (!m->localPort) {
			error = "no free UDP port for media";
			MediaDestroy(m);
			return nullptr;
		}
	}
	// A video keyframe arrives as one burst, ask for room for several
	int wanted = 1024 * 1024;
	setsockopt(m->socket, SOL_SOCKET, SO_RCVBUF, (const char*)&wanted, sizeof(wanted));
	unsigned long nonBlocking = 1;
	ioctlsocket(m->socket, FIONBIO, &nonBlocking);
	int bufferSize = 0, optionLength = sizeof(bufferSize);
	getsockopt(m->socket, SOL_SOCKET, SO_RCVBUF, (char*)&bufferSize, &optionLength);
	Log("Media socket on port %d, receive buffer %d KB", m->localPort, bufferSize / 1024);
	return m;
}

const std::string& MediaUfrag(Media* m) { return m->ufrag; }
const std::string& MediaPwd(Media* m) { return m->pwd; }
const std::string& MediaFingerprint(Media* m) { return m->fingerprint; }
int MediaLocalPort(Media* m) { return m->localPort; }
bool MediaIceConnected(Media* m) { return m->iceConnected; }
bool MediaDtlsConnected(Media* m) { return m->dtlsConnected; }
const MediaStats& MediaGetStats(Media* m) { return m->stats; }
const std::string& MediaFailure(Media* m) { return m->failure; }
bool MediaUsingProxy(Media* m) { return m->proxyEnabled; }

void MediaSetRemote(Media* m, const std::string& ufrag, const std::string& pwd, const std::string& fingerprint, int videoPt,
	int rtxPt, int audioPt) {
	m->remoteUfrag = ufrag;
	m->remotePwd = pwd;
	m->remoteFingerprint = fingerprint;
	m->videoPt = videoPt;
	m->rtxPt = rtxPt;
	m->audioPt = audioPt;
}

void MediaSetTarget(Media* m, IN_ADDR address, int port) {
	if (m->iceConnected)
		return;
	memset(&m->target, 0, sizeof(m->target));
	m->target.sin_family = AF_INET;
	m->target.sin_addr = address;
	m->target.sin_port = htons((uint16_t)port);
	if (!m->haveTarget)
		m->iceStart = Ms();
	m->haveTarget = true;
	m->lastCheck = 0;
}

void Peak(unsigned int& peak, DWORD start) {
	DWORD took = Ms() - start;
	if (took > peak)
		peak = took;
}

bool MediaPoll(Media* m, unsigned int timeoutMs) {
	DWORD end = Ms() + timeoutMs;
	unsigned char buffer[2060];
	do {
		if (!m->failure.empty())
			return false;
		DWORD now = Ms();
		if (m->haveTarget) {
			if (!m->iceConnected) {
				if (now - m->lastCheck >= (m->checksSent < 50 ? 100u : 500u))
					SendCheck(m);
				if (now - m->iceStart > ICE_TIMEOUT_MS)
					Fail(m, "the server never answered the ICE checks");
			} else if (now - m->lastCheck >= 2500) {
				SendCheck(m);    // consent freshness, keeps the NAT mapping open too
			}
		}
		DWORD section = Ms();
		if (m->iceConnected && m->failure.empty())
			DriveDtls(m);
		Peak(m->peaks.dtlsMs, section);
		if (m->srtpReady) {
			section = Ms();
			DeliverVideo(m);
			Peak(m->peaks.deliverMs, section);
			section = Ms();
			bool nackDue = false;
			for (size_t i = 0; i < m->missing.size() && !nackDue; i++)
				nackDue = now - m->missing[i].lastNack >= (DWORD)NACK_RETRY_MS && m->missing[i].tries < NACK_TRIES;
			if (nackDue || now - m->lastReport >= (DWORD)REPORT_INTERVAL_MS)
				SendFeedback(m, false);
			if (m->twccId && (now - m->lastTwcc >= (DWORD)TWCC_INTERVAL_MS || m->arrivals.size() >= TWCC_MAX_PACKETS))
				SendTransportFeedback(m);
			Peak(m->peaks.feedbackMs, section);
		}
		section = Ms();
		if (m->sctp) {
			SctpPoll(m->sctp);
			if (SctpEstablished(m->sctp) && m->inputStream < 0) {
				m->inputStream = SctpOpenChannel(m->sctp, "input_channel_v1", 0);
				m->partialStream = SctpOpenChannel(m->sctp, "input_channel_partially_reliable", 300);
			}
			if (!m->inputReady && m->inputStream >= 0 && SctpChannelOpen(m->sctp, m->inputStream)) {
				m->inputReady = true;
				Log("Input channel open");
			}
		}
		Peak(m->peaks.sctpMs, section);

		DWORD left = end - Ms();
		if ((LONG)left < 0)
			left = 0;
		fd_set readable;
		FD_ZERO(&readable);
		FD_SET(m->socket, &readable);
		if (m->proxyEnabled)
			FD_SET(m->controlSocket, &readable);
		timeval wait = { 0, (long)((left < 10 ? left : 10) * 1000) };
		// The longest time nothing was read: packets pile up in the socket buffer meanwhile
		DWORD before = Ms();
		if (m->lastRead && before - m->lastRead > m->peaks.stallMs)
			m->peaks.stallMs = before - m->lastRead;
		int ready = select(0, &readable, NULL, NULL, &wait);
		if (ready > 0) {
			if (m->proxyEnabled && FD_ISSET(m->controlSocket, &readable)) {
				char probe;
				int controlRead = recv(m->controlSocket, &probe, 1, MSG_PEEK);
				if (controlRead <= 0)
					Fail(m, "SOCKS5 control connection closed; UDP association is no longer available");
				else
					Fail(m, "unexpected data received on the SOCKS5 control connection");
			}
			section = Ms();
			unsigned int batch = 0;
			while (FD_ISSET(m->socket, &readable)) {
				sockaddr_in from;
				XenonSocklen fromLength = sizeof(from);
				int received = recvfrom(m->socket, (char*)buffer, sizeof(buffer), 0, (sockaddr*)&from, &fromLength);
				if (received <= 0)
					break;
				if (m->proxyEnabled) {
					// Only accept packets delivered by this association's relay, then unwrap RFC 1928's UDP header.
					if (from.sin_addr.s_addr != m->relay.sin_addr.s_addr || from.sin_port != m->relay.sin_port ||
						received < 10 || buffer[0] || buffer[1] || buffer[2] || buffer[3] != 1)
						continue;
					sockaddr_in source;
					memset(&source, 0, sizeof(source));
					source.sin_family = AF_INET;
					memcpy(&source.sin_addr, buffer + 4, 4);
					source.sin_port = htons((uint16_t)Get16(buffer + 8));
					memmove(buffer, buffer + 10, received - 10);
					received -= 10;
					from = source;
				}
				HandlePacket(m, buffer, (size_t)received, from);
				batch++;
			}
			if (batch > m->peaks.batch)
				m->peaks.batch = batch;
			Peak(m->peaks.packetsMs, section);
			if (m->srtpReady)
				DeliverVideo(m);
		}
		m->lastRead = Ms();
	} while ((LONG)(end - Ms()) > 0);
	return m->failure.empty();
}

MediaPeaks MediaTakePeaks(Media* m) {
	MediaPeaks peaks = m->peaks;
	memset(&m->peaks, 0, sizeof(m->peaks));
	return peaks;
}

void MediaSetInput(Media* m, InputEncoder* encoder) {
	m->input = encoder;
}

bool MediaInputReady(Media* m) {
	return m->inputReady;
}

bool MediaTakeSctpStats(Media* m, SctpStats& stats) {
	if (!m->sctp)
		return false;
	stats = SctpTakeStats(m->sctp);
	return true;
}

bool MediaSendInput(Media* m, const std::string& packet) {
	if (!m->inputReady || !m->sctp)
		return false;
	return SctpSend(m->sctp, m->inputStream, (const unsigned char*)packet.data(), packet.size());
}

void MediaSetTransportCc(Media* m, int extensionId) {
	m->twccId = extensionId;
}

bool MediaRequestKeyframe(Media* m) {
	if (!m->srtpReady || !m->videoStarted || Ms() - m->lastPli < (DWORD)PLI_INTERVAL_MS)
		return false;
	m->lastPli = Ms();
	SendFeedback(m, true);
	return true;
}

void MediaSetVideoSink(Media* m, VideoSink sink, void* context) {
	m->videoSink = sink;
	m->videoContext = context;
}

void MediaSetAudioSink(Media* m, AudioSink sink, void* context) {
	m->audioSink = sink;
	m->audioContext = context;
}

void MediaDestroy(Media* m) {
	if (!m)
		return;
	SctpDestroy(m->sctp);
	if (m->dtlsConnected)
		mbedtls_ssl_close_notify(&m->ssl);
	if (m->srtpReady) {
		mbedtls_aes_free(&m->in.aes);
		mbedtls_md_free(&m->in.hmac);
		mbedtls_aes_free(&m->rtcpOut.aes);
		mbedtls_md_free(&m->rtcpOut.hmac);
	}
	delete[] m->slots;
	mbedtls_ssl_free(&m->ssl);
	mbedtls_ssl_config_free(&m->conf);
	mbedtls_x509_crt_free(&m->cert);
	mbedtls_pk_free(&m->key);
	if (m->socket != INVALID_SOCKET)
		closesocket(m->socket);
	if (m->controlSocket != INVALID_SOCKET)
		closesocket(m->controlSocket);
	delete m;
}
