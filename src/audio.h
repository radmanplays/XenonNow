#pragma once
#if defined(XENONNOW_XSDK)
#include "../xsdk/platform_legacy_xsdk.h"
#else
#include "platform.h"
#endif
#include <string>

// The stream's sound: Opus (48 kHz stereo) decoded with libopus on a thread of its own and played through XAudio2.
bool AudioStart(std::string& error);
void AudioStop();

// Network thread: one decrypted RTP payload of the audio stream
void AudioPacket(const unsigned char* payload, size_t length, uint16_t seq);

struct AudioStats {
	unsigned int packets, decoded, errors;
	unsigned int concealed;     // missing packets filled in from the next one's FEC data or by concealment
	unsigned int dropped;       // decoded frames skipped to keep the delay down, or packets that came too late
	unsigned int underruns;     // times the sound ran dry and started again
	unsigned int queuedMsMax;   // most sound waiting to be played since the last AudioGetStats
};
AudioStats AudioGetStats();
