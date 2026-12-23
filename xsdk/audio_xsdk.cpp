#include "audio_xsdk.h"

#include "xsdk/audio.h"

namespace XenonNowXsdk {

bool OpenAudioOutput(uint32_t framesAhead)
{
    return NT_SUCCESS(xsdk_audio_open(framesAhead));
}

bool SubmitStereoPcm16(const int16_t* samples, size_t frameCount, uint32_t timeoutMs)
{
    if (!samples && frameCount)
        return false;

    size_t offset = 0;
    while (offset < frameCount) {
        float* output = nullptr;
        if (!NT_SUCCESS(xsdk_audio_next_frame(timeoutMs, &output)) || !output)
            return false;

        for (size_t i = 0; i < XSDK_AUDIO_FRAME_SAMPLES; ++i) {
            const size_t source = offset + i;
            const float left = source < frameCount
                ? static_cast<float>(samples[source * 2]) / 32768.0f : 0.0f;
            const float right = source < frameCount
                ? static_cast<float>(samples[source * 2 + 1]) / 32768.0f : 0.0f;

            output[XSDK_AUDIO_FRONT_LEFT * XSDK_AUDIO_FRAME_SAMPLES + i] = left;
            output[XSDK_AUDIO_FRONT_RIGHT * XSDK_AUDIO_FRAME_SAMPLES + i] = right;
            output[XSDK_AUDIO_CENTER * XSDK_AUDIO_FRAME_SAMPLES + i] = 0.0f;
            output[XSDK_AUDIO_LOW_FREQUENCY * XSDK_AUDIO_FRAME_SAMPLES + i] = 0.0f;
            output[XSDK_AUDIO_BACK_LEFT * XSDK_AUDIO_FRAME_SAMPLES + i] = 0.0f;
            output[XSDK_AUDIO_BACK_RIGHT * XSDK_AUDIO_FRAME_SAMPLES + i] = 0.0f;
        }

        xsdk_audio_queue_frame();
        offset += XSDK_AUDIO_FRAME_SAMPLES;
    }
    return true;
}

void CloseAudioOutput()
{
    xsdk_audio_close();
}

} // namespace XenonNowXsdk
