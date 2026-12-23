#pragma once

#include <cstddef>
#include <cstdint>

namespace XenonNowXsdk {
// Starts the native 48 kHz, six-channel XSDK render driver.
bool OpenAudioOutput(uint32_t framesAhead = 8);
// Queues interleaved signed 16-bit stereo PCM. Output is planar six-channel
// float; unused center, LFE and rear channels are silent.
bool SubmitStereoPcm16(const int16_t* samples, size_t frameCount, uint32_t timeoutMs);
// Stops the render driver and releases its queue.
void CloseAudioOutput();
}
