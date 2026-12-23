#pragma once
#if defined(XENONNOW_XSDK)
#include "../xsdk/platform_legacy_xsdk.h"
#else
#include "platform.h"
#endif
#include <string>

// The subset of SCTP (RFC 4960) and DCEP (RFC 8832) WebRTC data channels need, carried over the DTLS connection:
// association setup from either side, DATA with SACK and retransmission, heartbeats, and channels opened by name.
struct Sctp;

// Hands one SCTP packet to DTLS
typedef void (*SctpOutput)(void* context, const unsigned char* data, size_t length);
// A complete message on a channel, from the peer
typedef void (*SctpMessage)(void* context, int stream, const std::string& label, const unsigned char* data, size_t length);

Sctp* SctpCreate(SctpOutput output, SctpMessage message, void* context);
void SctpDestroy(Sctp* sctp);

// Starts the association (sends INIT). The peer may start it too.
void SctpStart(Sctp* sctp);
// One SCTP packet out of DTLS
void SctpReceive(Sctp* sctp, const unsigned char* data, size_t length);
// Retransmits what the peer hasn't acknowledged, call often
void SctpPoll(Sctp* sctp);
bool SctpEstablished(Sctp* sctp);

struct SctpStats {
	unsigned int retransmits, fastRetransmits;  // messages resent after the timer, or after SACKs reported them missing
	unsigned int slowestAckMs;                  // longest from sending to acknowledgement since the last call
	unsigned int ackMsTotal, acks;              // for the average, since the last call
};
SctpStats SctpTakeStats(Sctp* sctp);

// Opens a channel once the association is up. lifetimeMs > 0 makes it unordered and partially reliable.
// Returns the stream id (even, we're the DTLS client), or -1.
int SctpOpenChannel(Sctp* sctp, const char* label, int lifetimeMs);
bool SctpChannelOpen(Sctp* sctp, int stream);
bool SctpSend(Sctp* sctp, int stream, const unsigned char* data, size_t length);
