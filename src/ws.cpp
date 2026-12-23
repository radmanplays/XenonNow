#include "ws.h"
#if defined(XENONNOW_XSDK)
#include "net_xsdk.h"
#include "../xsdk/platform_legacy_xsdk.h"
#else
#include "net.h"
#include "platform.h"
#endif
#include <string.h>
#include <mbedtls/sha1.h>
#include <ctype.h>
#include <new>

struct WebSocket {
	TlsConnection* tls;
	std::string pending;    // bytes read past the current frame
	std::string fragmentedText;
	bool fragmentedMessage;
};

static std::string Base64(const unsigned char* data, size_t length) {
	static const char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	for (size_t i = 0; i < length; i += 3) {
		unsigned int v = data[i] << 16;
		if (i + 1 < length) v |= data[i + 1] << 8;
		if (i + 2 < length) v |= data[i + 2];
		out += table[(v >> 18) & 63];
		out += table[(v >> 12) & 63];
		out += i + 1 < length ? table[(v >> 6) & 63] : '=';
		out += i + 2 < length ? table[v & 63] : '=';
	}
	return out;
}

static bool IsTokenChar(unsigned char c) {
	if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
		(c >= 'a' && c <= 'z'))
		return true;
	return c == '!' || c == '#' || c == '(const std::string& value) {
	std::string result = value;
	for (size_t i = 0; i < result.size(); ++i)
		result[i] = (char)tolower((unsigned char)result[i]);
	return result;
}

static std::string TrimAscii(const std::string& value) {
	size_t first = value.find_first_not_of(" \t");
	if (first == std::string::npos)
		return std::string();
	size_t last = value.find_last_not_of(" \t");
	return value.substr(first, last - first + 1);
}

static bool HeaderValue(const std::string& headers, const char* wanted, std::string& value) {
	value.clear();
	bool found = false;
	size_t at = headers.find("\r\n");
	if (at == std::string::npos)
		return false;
	at += 2;
	while (at < headers.size()) {
		size_t end = headers.find("\r\n", at);
		if (end == std::string::npos || end == at)
			break;
		std::string line = headers.substr(at, end - at);
		size_t colon = line.find(':');
		if (colon == std::string::npos || colon == 0 ||
			line[0] == ' ' || line[0] == '\t')
			return false;
		for (size_t i = 0; i < colon; ++i) {
			if (!IsTokenChar((unsigned char)line[i]))
				return false;
		}
		std::string headerValue = TrimAscii(line.substr(colon + 1));
		for (size_t i = 0; i < headerValue.size(); ++i) {
			unsigned char c = (unsigned char)headerValue[i];
			if ((c < 0x20 && c != '\t') || c == 0x7F)
				return false;
		}
		if (LowerAscii(line.substr(0, colon)) == wanted) {
			if (found)
				return false;
			value = headerValue;
			found = true;
		}
		at = end + 2;
	}
	return found;
}

static bool ContainsHeaderToken(const std::string& value, const char* token) {
	size_t at = 0;
	while (at <= value.size()) {
		size_t end = value.find(',', at);
		if (end == std::string::npos)
			end = value.size();
		if (LowerAscii(TrimAscii(value.substr(at, end - at))) == token)
			return true;
		if (end == value.size())
			break;
		at = end + 1;
	}
	return false;
}

static std::string ExpectedWebSocketAccept(const std::string& key) {
	static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
	const std::string input = key + guid;
	unsigned char digest[20];
	if (mbedtls_sha1_ret((const unsigned char*)input.data(), input.size(), digest) != 0)
		return std::string();
	return Base64(digest, sizeof(digest));
}

static bool HasLineBreak(const std::string& value) {
	return value.find('\r') != std::string::npos || value.find('\n') != std::string::npos;
}

static bool HasHeaderControl(const std::string& value) {
	for (size_t i = 0; i < value.size(); ++i) {
		unsigned char c = (unsigned char)value[i];
		if (c < 0x20 || c == 0x7F)
			return true;
	}
	return false;
}

// Reads until pending holds at least count bytes. Returns 1, 0 on timeout, -1 on close or error.
static int Fill(WebSocket* ws, size_t count) {
	char buffer[4096];
	while (ws->pending.size() < count) {
		int read = TlsRead(ws->tls, buffer, sizeof(buffer));
		if (read == -2)
			return 0;
		if (read <= 0)
			return -1;
		ws->pending.append(buffer, read);
	}
	return 1;
}

WebSocket* WsConnect(const std::string& host, int port, const std::string& path, const std::string& protocol,
	const std::string& origin, const std::string& userAgent, std::string& error) {
	error.clear();
	if (host.empty() || port < 1 || port > 65535 || path.empty() || path[0] != '/' ||
		protocol.empty() || path.size() > 8192 || HasHeaderControl(host) || HasHeaderControl(origin) ||
		HasHeaderControl(userAgent) || HasLineBreak(path) || HasLineBreak(protocol)) {
		error = "invalid WebSocket connection parameters";
		return nullptr;
	}
	for (size_t i = 0; i < path.size(); ++i) {
		unsigned char c = (unsigned char)path[i];
		if (c <= 0x20 || c == 0x7F || c == '#') {
			error = "invalid WebSocket request target";
			return nullptr;
		}
	}
	for (size_t i = 0; i < protocol.size(); ++i) {
		if (!IsTokenChar((unsigned char)protocol[i])) {
			error = "invalid WebSocket subprotocol";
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
	const std::string request = "GET " + path + " HTTP/1.1\r\nHost: " + host +
		"\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " + key +
		"\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Protocol: " + protocol +
		"\r\nOrigin: " + origin + "\r\nUser-Agent: " + userAgent + "\r\n\r\n";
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

	size_t end;
	while ((end = ws->pending.find("\r\n\r\n")) == std::string::npos) {
		if (ws->pending.size() >= 16 * 1024 || Fill(ws, ws->pending.size() + 1) != 1) {
			error = "no complete WebSocket handshake reply";
			WsClose(ws);
			return nullptr;
		}
	}
	const std::string headerBlock = ws->pending.substr(0, end + 2);
	const size_t statusEnd = headerBlock.find("\r\n");
	const std::string status = statusEnd == std::string::npos ? std::string() : headerBlock.substr(0, statusEnd);
	std::string upgrade, connection, accept, selectedProtocol;
	if (status.size() < 12 || status.compare(0, 12, "HTTP/1.1 101") != 0 ||
		(status.size() > 12 && status[12] != ' ') ||
		!HeaderValue(headerBlock, "upgrade", upgrade) ||
		!HeaderValue(headerBlock, "connection", connection) ||
		!HeaderValue(headerBlock, "sec-websocket-accept", accept) ||
		!HeaderValue(headerBlock, "sec-websocket-protocol", selectedProtocol)) {
		error = "invalid WebSocket upgrade response: " + status;
		WsClose(ws);
		return nullptr;
	}
	if (LowerAscii(upgrade) != "websocket" || !ContainsHeaderToken(connection, "upgrade") ||
		accept != expectedAccept || selectedProtocol != protocol) {
		error = "WebSocket handshake validation failed";
		WsClose(ws);
		return nullptr;
	}
	ws->pending.erase(0, end + 4);
	return ws;
}

static bool SendFrame(WebSocket* ws, unsigned char opcode, const std::string& payload) {
	if (!ws || !ws->tls || payload.size() > 4U * 1024U * 1024U)
		return false;
	if ((opcode & 0x08) != 0 && payload.size() > 125)
		return false;
	std::string frame;
	frame += (char)(0x80 | opcode);
	size_t length = payload.size();
	if (length < 126) {
		frame += (char)(0x80 | length);
	} else if (length < 65536) {
		frame += (char)(0x80 | 126);
		frame += (char)(length >> 8);
		frame += (char)length;
	} else {
		frame += (char)(0x80 | 127);
		for (int shift = 56; shift >= 0; shift -= 8)
			frame += (char)((unsigned long long)length >> shift);
	}
	unsigned char mask[4];
	RandomBytes(mask, sizeof(mask));
	frame.append((const char*)mask, 4);
	for (size_t i = 0; i < length; i++)
		frame += (char)(payload[i] ^ mask[i & 3]);
	return TlsWrite(ws->tls, frame.data(), frame.size());
}

bool WsSend(WebSocket* ws, const std::string& text) {
	return SendFrame(ws, 0x1, text);
}

int WsReceive(WebSocket* ws, std::string& text, unsigned int timeoutMs) {
	if (!ws || !ws->tls)
		return -1;
	TlsSetTimeout(ws->tls, timeoutMs);
	text.clear();
	const size_t maxMessageBytes = 4U * 1024U * 1024U;

	while (true) {
		int result = Fill(ws, 2);
		if (result != 1)
			return result;
		const unsigned char* p = (const unsigned char*)ws->pending.data();
		const bool final = (p[0] & 0x80) != 0;
		const unsigned char reserved = p[0] & 0x70;
		const unsigned char opcode = p[0] & 0x0F;
		const bool masked = (p[1] & 0x80) != 0;
		uint64_t length = p[1] & 0x7F;
		size_t header = 2;

		// The server must not mask frames; reserved bits are only valid with a negotiated extension.
		if (reserved != 0 || masked)
			return -1;
		if (opcode != 0x0 && opcode != 0x1 && opcode != 0x2 &&
			opcode != 0x8 && opcode != 0x9 && opcode != 0xA)
			return -1;

		if (length == 126) {
			if ((result = Fill(ws, 4)) != 1)
				return result;
			p = (const unsigned char*)ws->pending.data();
			length = ((uint64_t)p[2] << 8) | p[3];
			header = 4;
			if (length < 126)
				return -1;
		} else if (length == 127) {
			if ((result = Fill(ws, 10)) != 1)
				return result;
			p = (const unsigned char*)ws->pending.data();
			if (p[2] & 0x80)
				return -1;
			length = 0;
			for (int i = 0; i < 8; ++i)
				length = (length << 8) | p[2 + i];
			header = 10;
			if (length < 65536)
				return -1;
		}

		const bool control = (opcode & 0x08) != 0;
		if (length > maxMessageBytes || (control && (!final || length > 125)))
			return -1;
		if (opcode == 0x0 && !ws->fragmentedMessage)
			return -1;
		if ((opcode == 0x1 || opcode == 0x2) && ws->fragmentedMessage)
			return -1;
		if (opcode == 0x2)
			return -1; // NVST signalling carries text only

		// Once a frame header has arrived, allow enough time to finish its payload.
		TlsSetTimeout(ws->tls, 15000);
		if ((result = Fill(ws, header + (size_t)length)) != 1)
			return -1;
		const std::string payload = ws->pending.substr(header, (size_t)length);
		ws->pending.erase(0, header + (size_t)length);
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
			if (ws->fragmentedText.size() + payload.size() > maxMessageBytes)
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

bool WsReadable(WebSocket* ws) {
	return ws && (!ws->pending.empty() || (ws->tls && TlsReadable(ws->tls)));
}

void WsClose(WebSocket* ws) {
	if (!ws)
		return;
	SendFrame(ws, 0x8, std::string());
	TlsClose(ws->tls);
	delete ws;
}
 || c == '%' || c == '&' ||
		c == '\'' || c == '*' || c == '+' || c == '-' || c == '.' ||
		c == '^' || c == '_' || c == 0x60 || c == '|' || c == '~';
}

static std::string LowerAscii(const std::string& value) {
	std::string result = value;
	for (size_t i = 0; i < result.size(); ++i)
		result[i] = (char)tolower((unsigned char)result[i]);
	return result;
}

static std::string TrimAscii(const std::string& value) {
	size_t first = value.find_first_not_of(" \t");
	if (first == std::string::npos)
		return std::string();
	size_t last = value.find_last_not_of(" \t");
	return value.substr(first, last - first + 1);
}

static bool HeaderValue(const std::string& headers, const char* wanted, std::string& value) {
	value.clear();
	bool found = false;
	size_t at = headers.find("\r\n");
	if (at == std::string::npos)
		return false;
	at += 2;
	while (at < headers.size()) {
		size_t end = headers.find("\r\n", at);
		if (end == std::string::npos || end == at)
			break;
		std::string line = headers.substr(at, end - at);
		size_t colon = line.find(':');
		if (colon == std::string::npos || colon == 0)
			return false;
		if (LowerAscii(TrimAscii(line.substr(0, colon))) == wanted) {
			if (found)
				return false;
			value = TrimAscii(line.substr(colon + 1));
			found = true;
		}
		at = end + 2;
	}
	return found;
}

static bool ContainsHeaderToken(const std::string& value, const char* token) {
	size_t at = 0;
	while (at <= value.size()) {
		size_t end = value.find(',', at);
		if (end == std::string::npos)
			end = value.size();
		if (LowerAscii(TrimAscii(value.substr(at, end - at))) == token)
			return true;
		if (end == value.size())
			break;
		at = end + 1;
	}
	return false;
}

static std::string ExpectedWebSocketAccept(const std::string& key) {
	static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
	const std::string input = key + guid;
	unsigned char digest[20];
	if (mbedtls_sha1_ret((const unsigned char*)input.data(), input.size(), digest) != 0)
		return std::string();
	return Base64(digest, sizeof(digest));
}

static bool HasLineBreak(const std::string& value) {
	return value.find('\r') != std::string::npos || value.find('\n') != std::string::npos;
}

// Reads until pending holds at least count bytes. Returns 1, 0 on timeout, -1 on close or error.
static int Fill(WebSocket* ws, size_t count) {
	char buffer[4096];
	while (ws->pending.size() < count) {
		int read = TlsRead(ws->tls, buffer, sizeof(buffer));
		if (read == -2)
			return 0;
		if (read <= 0)
			return -1;
		ws->pending.append(buffer, read);
	}
	return 1;
}

WebSocket* WsConnect(const std::string& host, int port, const std::string& path, const std::string& protocol,
	const std::string& origin, const std::string& userAgent, std::string& error) {
	error.clear();
	if (host.empty() || port < 1 || port > 65535 || path.empty() || path[0] != '/' ||
		protocol.empty() || HasLineBreak(host) || HasLineBreak(path) || HasLineBreak(protocol) ||
		HasLineBreak(origin) || HasLineBreak(userAgent)) {
		error = "invalid WebSocket connection parameters";
		return nullptr;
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
	const std::string request = "GET " + path + " HTTP/1.1\r\nHost: " + host +
		"\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " + key +
		"\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Protocol: " + protocol +
		"\r\nOrigin: " + origin + "\r\nUser-Agent: " + userAgent + "\r\n\r\n";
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

	size_t end;
	while ((end = ws->pending.find("\r\n\r\n")) == std::string::npos) {
		if (ws->pending.size() >= 16 * 1024 || Fill(ws, ws->pending.size() + 1) != 1) {
			error = "no complete WebSocket handshake reply";
			WsClose(ws);
			return nullptr;
		}
	}
	const std::string headerBlock = ws->pending.substr(0, end + 2);
	const size_t statusEnd = headerBlock.find("\r\n");
	const std::string status = statusEnd == std::string::npos ? std::string() : headerBlock.substr(0, statusEnd);
	std::string upgrade, connection, accept, selectedProtocol;
	if (status.size() < 12 || status.compare(0, 12, "HTTP/1.1 101") != 0 ||
		(status.size() > 12 && status[12] != ' ') ||
		!HeaderValue(headerBlock, "upgrade", upgrade) ||
		!HeaderValue(headerBlock, "connection", connection) ||
		!HeaderValue(headerBlock, "sec-websocket-accept", accept) ||
		!HeaderValue(headerBlock, "sec-websocket-protocol", selectedProtocol)) {
		error = "invalid WebSocket upgrade response: " + status;
		WsClose(ws);
		return nullptr;
	}
	if (LowerAscii(upgrade) != "websocket" || !ContainsHeaderToken(connection, "upgrade") ||
		accept != expectedAccept || (!selectedProtocol.empty() && selectedProtocol != protocol)) {
		error = "WebSocket handshake validation failed";
		WsClose(ws);
		return nullptr;
	}
	ws->pending.erase(0, end + 4);
	return ws;
}

static bool SendFrame(WebSocket* ws, unsigned char opcode, const std::string& payload) {
	std::string frame;
	frame += (char)(0x80 | opcode);
	size_t length = payload.size();
	if (length < 126) {
		frame += (char)(0x80 | length);
	} else if (length < 65536) {
		frame += (char)(0x80 | 126);
		frame += (char)(length >> 8);
		frame += (char)length;
	} else {
		frame += (char)(0x80 | 127);
		for (int shift = 56; shift >= 0; shift -= 8)
			frame += (char)((unsigned long long)length >> shift);
	}
	unsigned char mask[4];
	RandomBytes(mask, sizeof(mask));
	frame.append((const char*)mask, 4);
	for (size_t i = 0; i < length; i++)
		frame += (char)(payload[i] ^ mask[i & 3]);
	return TlsWrite(ws->tls, frame.data(), frame.size());
}

bool WsSend(WebSocket* ws, const std::string& text) {
	return SendFrame(ws, 0x1, text);
}

int WsReceive(WebSocket* ws, std::string& text, unsigned int timeoutMs) {
	if (!ws || !ws->tls)
		return -1;
	TlsSetTimeout(ws->tls, timeoutMs);
	text.clear();
	const size_t maxMessageBytes = 4U * 1024U * 1024U;

	while (true) {
		int result = Fill(ws, 2);
		if (result != 1)
			return result;
		const unsigned char* p = (const unsigned char*)ws->pending.data();
		const bool final = (p[0] & 0x80) != 0;
		const unsigned char reserved = p[0] & 0x70;
		const unsigned char opcode = p[0] & 0x0F;
		const bool masked = (p[1] & 0x80) != 0;
		uint64_t length = p[1] & 0x7F;
		size_t header = 2;

		// The server must not mask frames; reserved bits are only valid with a negotiated extension.
		if (reserved != 0 || masked)
			return -1;
		if (opcode != 0x0 && opcode != 0x1 && opcode != 0x2 &&
			opcode != 0x8 && opcode != 0x9 && opcode != 0xA)
			return -1;

		if (length == 126) {
			if ((result = Fill(ws, 4)) != 1)
				return result;
			p = (const unsigned char*)ws->pending.data();
			length = ((uint64_t)p[2] << 8) | p[3];
			header = 4;
			if (length < 126)
				return -1;
		} else if (length == 127) {
			if ((result = Fill(ws, 10)) != 1)
				return result;
			p = (const unsigned char*)ws->pending.data();
			if (p[2] & 0x80)
				return -1;
			length = 0;
			for (int i = 0; i < 8; ++i)
				length = (length << 8) | p[2 + i];
			header = 10;
			if (length < 65536)
				return -1;
		}

		const bool control = (opcode & 0x08) != 0;
		if (length > maxMessageBytes || (control && (!final || length > 125)))
			return -1;
		if (opcode == 0x0 && !ws->fragmentedMessage)
			return -1;
		if ((opcode == 0x1 || opcode == 0x2) && ws->fragmentedMessage)
			return -1;
		if (opcode == 0x2)
			return -1; // NVST signalling carries text only

		// Once a frame header has arrived, allow enough time to finish its payload.
		TlsSetTimeout(ws->tls, 15000);
		if ((result = Fill(ws, header + (size_t)length)) != 1)
			return -1;
		const std::string payload = ws->pending.substr(header, (size_t)length);
		ws->pending.erase(0, header + (size_t)length);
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
			if (ws->fragmentedText.size() + payload.size() > maxMessageBytes)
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

bool WsReadable(WebSocket* ws) {
	return !ws->pending.empty() || TlsReadable(ws->tls);
}

void WsClose(WebSocket* ws) {
	if (!ws)
		return;
	SendFrame(ws, 0x8, std::string());
	TlsClose(ws->tls);
	delete ws;
}
