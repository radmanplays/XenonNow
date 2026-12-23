#include "ws.h"
#if defined(XENONNOW_XSDK)
#include "net_xsdk.h"
#include "../xsdk/platform_legacy_xsdk.h"
#else
#include "net.h"
#include "platform.h"
#endif
#include <string.h>

struct WebSocket {
	TlsConnection* tls;
	std::string pending;    // bytes read past the current frame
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
	TlsConnection* tls = TlsConnect(host, port, error);
	if (!tls)
		return nullptr;
	unsigned char nonce[16];
	RandomBytes(nonce, sizeof(nonce));
	std::string request = "GET " + path + " HTTP/1.1\r\nHost: " + host + "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
		"Sec-WebSocket-Key: " + Base64(nonce, sizeof(nonce)) + "\r\nSec-WebSocket-Version: 13\r\n"
		"Sec-WebSocket-Protocol: " + protocol + "\r\nOrigin: " + origin + "\r\nUser-Agent: " + userAgent + "\r\n\r\n";
	if (!TlsWrite(tls, request.data(), request.size())) {
		error = "sending the WebSocket handshake failed";
		TlsClose(tls);
		return nullptr;
	}
	WebSocket* ws = new WebSocket;
	ws->tls = tls;
	size_t end;
	while ((end = ws->pending.find("\r\n\r\n")) == std::string::npos) {
		if (Fill(ws, ws->pending.size() + 1) != 1) {
			error = "no WebSocket handshake reply";
			WsClose(ws);
			return nullptr;
		}
	}
	std::string status = ws->pending.substr(0, ws->pending.find("\r\n"));
	if (status.find(" 101 ") == std::string::npos) {
		error = "WebSocket refused: " + status;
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
	TlsSetTimeout(ws->tls, timeoutMs);
	text.clear();
	while (true) {
		int result = Fill(ws, 2);
		if (result != 1)
			return result;
		const unsigned char* p = (const unsigned char*)ws->pending.data();
		bool final = (p[0] & 0x80) != 0;
		unsigned char opcode = p[0] & 0x0F;
		bool masked = (p[1] & 0x80) != 0;
		unsigned long long length = p[1] & 0x7F;
		size_t header = 2;
		if (length == 126) {
			if ((result = Fill(ws, 4)) != 1)
				return result;
			p = (const unsigned char*)ws->pending.data();
			length = (p[2] << 8) | p[3];
			header = 4;
		} else if (length == 127) {
			if ((result = Fill(ws, 10)) != 1)
				return result;
			p = (const unsigned char*)ws->pending.data();
			length = 0;
			for (int i = 0; i < 8; i++)
				length = (length << 8) | p[2 + i];
			header = 10;
		}
		if (length > 4 * 1024 * 1024)
			return -1;
		size_t maskOffset = header;
		if (masked)
			header += 4;
		// Once a frame has started, wait for all of it rather than splitting it at the timeout
		TlsSetTimeout(ws->tls, 15000);
		if ((result = Fill(ws, header + (size_t)length)) != 1)
			return -1;
		std::string payload = ws->pending.substr(header, (size_t)length);
		if (masked)
			for (size_t i = 0; i < payload.size(); i++)
				payload[i] ^= ws->pending[maskOffset + (i & 3)];
		ws->pending.erase(0, header + (size_t)length);
		TlsSetTimeout(ws->tls, timeoutMs);

		if (opcode == 0x8)
			return -1;
		if (opcode == 0x9) {
			SendFrame(ws, 0xA, payload);
			continue;
		}
		if (opcode == 0xA)
			continue;
		text += payload;
		if (final)
			return 1;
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
