#pragma once

#include "http_xsdk.h"
#include <string>

namespace XenonNowXsdk {

// Parses one complete HTTP/1.x response. Framing headers are checked for
// ambiguity before any body bytes are exposed to the caller.
bool ParseHttpResponse(const std::string& method, const std::string& raw,
                       HttpResponse& response, std::string& error);

} // namespace XenonNowXsdk
