#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace XenonNowXsdk {
bool OpenAudioOutput(uint32_t framesAhead = 8);
bool SubmitStereoPcm16(const int16_t* samples, size_t frameCount, uint32_t timeoutMs);
void CloseAudioOutput();

struct AudioStreamStats {
    uint32_t packets;
    uint32_t decoded;
    uint32_t errors;
    uint32_t concealed;
    uint32_t dropped;
    uint32_t queuedMsMax;
};

// Starts the Opus 1.5.2 stereo decoder, packet jitter queue and XSDK audio output.
bool AudioStreamStart(std::string& error);
void AudioStreamPacket(const unsigned char* payload, size_t length, uint16_t sequence);
AudioStreamStats AudioStreamGetStats();
void AudioStreamStop();
}
