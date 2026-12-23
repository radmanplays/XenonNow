#include "../src/audio.h"
#include "audio_xsdk.h"

bool AudioStart(std::string& error) { return XenonNowXsdk::AudioStreamStart(error); }
void AudioStop() { XenonNowXsdk::AudioStreamStop(); }
void AudioPacket(const unsigned char* payload, size_t length, uint16_t sequence) {
    XenonNowXsdk::AudioStreamPacket(payload, length, sequence);
}
AudioStats AudioGetStats() {
    const XenonNowXsdk::AudioStreamStats s = XenonNowXsdk::AudioStreamGetStats();
    AudioStats out{};
    out.packets = s.packets; out.decoded = s.decoded; out.errors = s.errors;
    out.concealed = s.concealed; out.dropped = s.dropped; out.underruns = 0;
    out.queuedMsMax = s.queuedMsMax;
    return out;
}
