#include "../src/video.h"

VideoStats VideoGetStats() { return VideoStats{}; }
bool VideoStart(std::string& error, const Settings&) {
    error = "H.264 decoding and XSDK frame presentation are not ported yet";
    return false;
}
void VideoStop() {}
std::string VideoBenchmark() { return "Decoder benchmark unavailable on XSDK"; }
void VideoPacket(const unsigned char*, size_t, uint16_t, uint32_t, bool) {}
bool VideoWaitingForKeyframe() { return true; }
void VideoStartRecording() {}
bool VideoLockFrame(VideoFrame&, unsigned int) { return false; }
void VideoNoteRender(unsigned int) {}
void VideoUnlockFrame() {}
