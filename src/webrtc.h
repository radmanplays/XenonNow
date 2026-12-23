#pragma once
#if defined(XENONNOW_XSDK)
#include "../xsdk/platform_legacy_xsdk.h"
#else
#include "platform.h"
#endif
#include <string>

// The media side of a GeForce NOW session on one UDP socket: ICE towards the ICE-lite server, a DTLS client
// handshake with use_srtp, then SRTP decryption of the incoming RTP. Single threaded, driven by MediaPoll.
struct Media;

struct MediaStats {
	unsigned int packets, bytes, rtcp, authFailures, unknownSsrc;
	unsigned int videoPackets, rtxPackets, audioPackets, otherPackets;
	unsigned int sps, pps, idr, frames;   // H.264 NAL units seen at the start of an access unit
	unsigned int nacks, recovered, unrecovered, plis, twccReports;
	unsigned int rttMs;     // from the last ICE consent check
};

// Diagnostics for packet loss: worst values since the last MediaTakePeaks
struct MediaPeaks {
	unsigned int stallMs;           // longest time the socket wasn't read
	unsigned int batch;             // most packets waiting in one read
	unsigned int gaps, longestGap;  // video sequence gaps seen, and the longest in packets
	unsigned int givenUp, longestGivenUp;   // gaps skipped after waiting, and the longest
	unsigned int recoverMs;         // slowest retransmission that still arrived
	// The slowest run of each part of the media loop, to find what keeps it from reading the socket
	unsigned int packetsMs, dtlsMs, deliverMs, feedbackMs, sctpMs;
};

// Generates the DTLS certificate and ICE credentials and binds the socket. A non-empty streamProxy must be a SOCKS5 URL.
Media* MediaCreate(const std::string& streamProxy, std::string& error);
bool MediaUsingProxy(Media* media);
const std::string& MediaUfrag(Media* media);
const std::string& MediaPwd(Media* media);
const std::string& MediaFingerprint(Media* media);
int MediaLocalPort(Media* media);

// The server's ICE credentials, certificate fingerprint and the payload types the answer accepted
void MediaSetRemote(Media* media, const std::string& ufrag, const std::string& pwd, const std::string& fingerprint,
	int videoPt, int rtxPt, int audioPt);
// Where the ICE checks go, can change while ICE hasn't succeeded yet (a trickled candidate)
void MediaSetTarget(Media* media, IN_ADDR address, int port);

// Runs for up to timeoutMs: reads packets, retransmits ICE checks and DTLS flights, decrypts media.
// Returns false once the connection has failed.
bool MediaPoll(Media* media, unsigned int timeoutMs);
bool MediaIceConnected(Media* media);
bool MediaDtlsConnected(Media* media);
const MediaStats& MediaGetStats(Media* media);
MediaPeaks MediaTakePeaks(Media* media);
const std::string& MediaFailure(Media* media);

// Called on the polling thread with each decrypted video RTP payload, in sequence order. Lost packets are NACKed and
// waited for (RTX) a little before the sink sees the gap.
typedef void (*VideoSink)(void* context, const unsigned char* payload, size_t length, uint16_t seq, uint32_t timestamp,
	bool marker);
void MediaSetVideoSink(Media* media, VideoSink sink, void* context);
// Called on the polling thread with each decrypted audio RTP payload as it arrives (no reordering or NACKs)
typedef void (*AudioSink)(void* context, const unsigned char* payload, size_t length, uint16_t seq);
void MediaSetAudioSink(Media* media, AudioSink sink, void* context);
// Input over the "input_channel_v1" data channel. The encoder learns the server's protocol version from its handshake.
struct InputEncoder;
void MediaSetInput(Media* media, InputEncoder* encoder);
bool MediaInputReady(Media* media);
// Resends and the slowest acknowledgement of data channel messages since the last call
struct SctpStats;
bool MediaTakeSctpStats(Media* media, SctpStats& stats);
bool MediaSendInput(Media* media, const std::string& packet);
// Turns on transport-wide congestion control feedback for this RTP header extension id
void MediaSetTransportCc(Media* media, int extensionId);
// Asks the server for a keyframe (RTCP PLI), at most every 400 ms
// True when a PLI went out now, false while the last one is too recent or video hasn't started
bool MediaRequestKeyframe(Media* media);

void MediaDestroy(Media* media);
