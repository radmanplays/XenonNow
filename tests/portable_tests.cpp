#include "json.h"
#include "qr.h"
#include "sdp.h"
#include "../src/ws_protocol.h"
#include "../xsdk/http_protocol.h"

#include <cassert>
#include <string>
#include <vector>

namespace {
void TestJson()
{
    const std::string input =
        "{\"access_token\":\"sample\",\"expires_at\":171234,"
        "\"enabled\":true,\"items\":[\"first\",\"second\"]}";
    Json* root = JsonParse(input);
    assert(root != nullptr);
    assert(JsonString(root, "access_token") == "sample");
    assert(JsonNumber(root, "expires_at", 0) == 171234);
    const Json* enabled = JsonGet(root, "enabled");
    assert(enabled != nullptr && enabled->type == JSON_BOOL && enabled->number == 1);
    const Json* items = JsonGet(root, "items");
    assert(items != nullptr && items->type == JSON_ARRAY);
    assert(items->child != nullptr && items->child->text == "first");
    JsonFree(root);

    assert(JsonParse("{") == nullptr);
    assert(JsonParse("{\"value\":1} trailing") == nullptr);
    assert(JsonParse("{\"value\":01}") == nullptr);
    assert(JsonParse("{\"value\":1e}") == nullptr);
    assert(JsonParse("{\"value\":\"\\uD800\"}") == nullptr);
    assert(JsonParse("{\"value\":\"\\uDC00\"}") == nullptr);
    const std::string invalidControl = std::string("{\"value\":\"") + '\x01' + "\"}";
    assert(JsonParse(invalidControl) == nullptr);
    Json* surrogatePair = JsonParse("{\"value\":\"\\uD83D\\uDE00\"}");
    assert(surrogatePair != nullptr);
    JsonFree(surrogatePair);
}


void TestWebSocketUpgrade()
{
    const std::string valid =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: keep-alive, Upgrade\r\n"
        "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n"
        "Sec-WebSocket-Protocol: x-nv-sessionid.demo-123\r\n";
    std::string error;
    assert(WsValidateUpgradeResponse(valid,
        "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=", "x-nv-sessionid.demo-123", error));
    assert(!WsValidateUpgradeResponse(valid,
        "incorrect-accept", "x-nv-sessionid.demo-123", error));
    assert(!WsValidateUpgradeResponse(valid,
        "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=", "different-protocol", error));

    const std::string duplicate =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n"
        "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n"
        "Sec-WebSocket-Protocol: x-nv-sessionid.demo-123\r\n";
    assert(!WsValidateUpgradeResponse(duplicate,
        "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=", "x-nv-sessionid.demo-123", error));

    const std::string refused =
        "HTTP/1.1 200 OK\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n"
        "Sec-WebSocket-Protocol: x-nv-sessionid.demo-123\r\n";
    assert(!WsValidateUpgradeResponse(refused,
        "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=", "x-nv-sessionid.demo-123", error));

    const std::string control =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\x01\r\n"
        "Sec-WebSocket-Protocol: x-nv-sessionid.demo-123\r\n";
    assert(!WsValidateUpgradeResponse(control,
        "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=", "x-nv-sessionid.demo-123", error));
}

void TestHttpResponses()
{
    using XenonNowXsdk::HttpResponse;
    using XenonNowXsdk::ParseHttpResponse;
    HttpResponse response{};
    std::string error;
    const std::string fixed =
        "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nLocation: /next\r\n\r\nhello";
    assert(ParseHttpResponse("GET", fixed, response, error));
    assert(response.status == 200 && response.body == "hello");
    assert(response.location == "/next");

    const std::string chunked =
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
        "4;name=value\r\ntest\r\n0\r\nX-Trace: ok\r\n\r\n";
    assert(ParseHttpResponse("GET", chunked, response, error));
    assert(response.body == "test");

    const std::string head =
        "HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n";
    assert(ParseHttpResponse("HEAD", head, response, error));
    assert(response.body.empty());
    assert(!ParseHttpResponse("HEAD",
        "HTTP/1.1 200 OK\\r\\nContent-Length: 1\\r\\n\\r\\nx", response, error));

    assert(!ParseHttpResponse("GET",
        "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nContent-Length: 5\r\n\r\nhello",
        response, error));
    assert(!ParseHttpResponse("GET",
        "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nTransfer-Encoding: chunked\r\n\r\n"
        "0\r\n\r\n", response, error));
    assert(!ParseHttpResponse("GET",
        "HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nhello",
        response, error));
    assert(!ParseHttpResponse("GET",
        "HTTP/1.1 100 Continue\r\n\r\n", response, error));
    assert(!ParseHttpResponse("GET",
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip\r\n\r\nbody",
        response, error));
    assert(!ParseHttpResponse("GET",
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
        "6\r\nshort\r\n0\r\n\r\n", response, error));
}

void TestQr()
{
    std::vector<bool> modules;
    int side = 0;
    assert(QrEncode("https://example.com", modules, side));
    assert(side >= 21 && (side - 17) % 4 == 0);
    assert(modules.size() == static_cast<size_t>(side * side));
    assert(!QrEncode(std::string(4000, 'x'), modules, side));
}

void TestSdp()
{
    const std::string offerText =
        "v=0\r\n"
        "a=ice-ufrag:remoteUfrag\r\n"
        "a=ice-pwd:remotePassword123456789\r\n"
        "a=fingerprint:sha-256 AA:BB:CC:DD\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 96 97\r\n"
        "a=mid:0\r\n"
        "a=sendonly\r\n"
        "a=rtpmap:96 H264/90000\r\n"
        "a=fmtp:96 packetization-mode=1;profile-level-id=42e01f\r\n"
        "a=rtpmap:97 rtx/90000\r\n"
        "a=fmtp:97 apt=96\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
        "a=mid:1\r\n"
        "a=sendonly\r\n"
        "a=rtpmap:111 opus/48000/2\r\n"
        "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n"
        "a=mid:2\r\n";

    Offer offer{};
    std::string error;
    assert(ParseOffer(offerText, offer, error));
    assert(offer.ufrag == "remoteUfrag");
    assert(offer.pwd == "remotePassword123456789");
    assert(offer.videoPt == 96 && offer.rtxPt == 97 && offer.audioPt == 111);
    assert(offer.kinds.size() == 3);

    Answer answer{};
    answer.ufrag = "localUfrag";
    answer.pwd = "localPassword123456789";
    answer.fingerprint = "11:22:33:44";
    answer.width = 1280;
    answer.height = 720;
    answer.fps = 30;
    answer.maxKbps = 8000;
    answer.slices = 4;
    const std::string answerText = BuildAnswer(offer, answer);
    assert(answerText.find("m=video 9 UDP/TLS/RTP/SAVPF 96 97") != std::string::npos);
    assert(answerText.find("m=audio 9 UDP/TLS/RTP/SAVPF 111") != std::string::npos);
    assert(answerText.find("m=application 9 UDP/DTLS/SCTP webrtc-datachannel") != std::string::npos);

    Offer invalid{};
    assert(!ParseOffer("v=0\r\nm=video 9 RTP/AVP 96\r\n", invalid, error));
    assert(!error.empty());
}
} // namespace

int main()
{
    TestJson();
    TestWebSocketUpgrade();
    TestHttpResponses();
    TestQr();
    TestSdp();
    return 0;
}
