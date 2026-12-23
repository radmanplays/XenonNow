#include "audio_xsdk.h"

#include "xsdk/audio.h"

namespace XenonNowXsdk {
namespace {
int16_t pendingStereo[XSDK_AUDIO_FRAME_SAMPLES * 2];
size_t pendingSamples = 0;

bool QueueFrame(uint32_t timeoutMs)
{
    float* output = nullptr;
    if (!NT_SUCCESS(xsdk_audio_next_frame(timeoutMs, &output)) || !output)
        return false;
    for (size_t i = 0; i < XSDK_AUDIO_FRAME_SAMPLES; ++i) {
        output[XSDK_AUDIO_FRONT_LEFT * XSDK_AUDIO_FRAME_SAMPLES + i] =
            static_cast<float>(pendingStereo[i * 2]) / 32768.0f;
        output[XSDK_AUDIO_FRONT_RIGHT * XSDK_AUDIO_FRAME_SAMPLES + i] =
            static_cast<float>(pendingStereo[i * 2 + 1]) / 32768.0f;
        output[XSDK_AUDIO_CENTER * XSDK_AUDIO_FRAME_SAMPLES + i] = 0.0f;
        output[XSDK_AUDIO_LOW_FREQUENCY * XSDK_AUDIO_FRAME_SAMPLES + i] = 0.0f;
        output[XSDK_AUDIO_BACK_LEFT * XSDK_AUDIO_FRAME_SAMPLES + i] = 0.0f;
        output[XSDK_AUDIO_BACK_RIGHT * XSDK_AUDIO_FRAME_SAMPLES + i] = 0.0f;
    }
    xsdk_audio_queue_frame();
    pendingSamples = 0;
    return true;
}
}

bool OpenAudioOutput(uint32_t framesAhead)
{
    pendingSamples = 0;
    return NT_SUCCESS(xsdk_audio_open(framesAhead));
}

bool SubmitStereoPcm16(const int16_t* samples, size_t frameCount, uint32_t timeoutMs)
{
    if (!samples && frameCount)
        return false;
    size_t offset = 0;
    while (offset < frameCount) {
        const size_t room = XSDK_AUDIO_FRAME_SAMPLES - pendingSamples;
        const size_t count = frameCount - offset < room ? frameCount - offset : room;
        for (size_t i = 0; i < count; ++i) {
            pendingStereo[(pendingSamples + i) * 2] = samples[(offset + i) * 2];
            pendingStereo[(pendingSamples + i) * 2 + 1] = samples[(offset + i) * 2 + 1];
        }
        pendingSamples += count;
        offset += count;
        if (pendingSamples == XSDK_AUDIO_FRAME_SAMPLES && !QueueFrame(timeoutMs))
            return false;
    }
    return true;
}

void CloseAudioOutput()
{
    pendingSamples = 0;
    xsdk_audio_close();
}

} // namespace XenonNowXsdk
