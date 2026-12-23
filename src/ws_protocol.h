#pragma once

#include <string>

// Validates an HTTP/1.1 WebSocket upgrade response against the expected RFC 6455
// accept value and the single subprotocol requested by the client.
bool WsValidateUpgradeResponse(const std::string& headers,
                               const std::string& expectedAccept,
                               const std::string& requestedProtocol,
                               std::string& error);
