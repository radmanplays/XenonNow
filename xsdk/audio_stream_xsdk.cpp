#include "audio_xsdk.h"

#include "platform_xsdk.h"
#include <opus.h>
#include <deque>
#include <vector>
#include <cstring>

namespace XenonNowXsdk {
namespace {
constexpr int kRate = 48000;
constexpr int kChannels = 2;
constexpr int kMaxFrame = kRate * 120 / 1000;
constexpr size_t kMaxPackets = 50;
constexpr int kMaxConceal = 5;
constexpr size_t kPrebufferSamples = kRate * 80 / 1000;
constexpr size_t kMaxQueuedSamples = kRate * 200 / 1000;

struct Packet {
    std::vector<unsigned char> bytes;
    uint16_t sequence;
};

pthread_mutex_t gLock;
pthread_t gThread;
bool gLockReady = false;
bool gThreadReady = false;
bool gStopping = false;
bool gPrimed = false;
std::deque<Packet> gPackets;
size_t gQueuedSamples = 0;
std::vector<int16_t> gPrebuffer;
AudioStreamStats gStats{};
OpusDecoder* gDecoder = nullptr;
bool gHaveSequence = false;
uint16_t gNextSequence = 0;
int gLastFrame = kRate / 50;

void Count(uint32_t AudioStreamStats::*field)
{
    pthread_mutex_lock(&gLock);
    ++(gStats.*field);
    pthread_mutex_unlock(&gLock);
}

bool DecodeFrame(const unsigned char* data, int length, int frameSize, bool fec)
{
    static int16_t pcm[kMaxFrame * kChannels];
    const int samples = opus_decode(gDecoder, data, length, pcm, frameSize, fec ? 1 : 0);
    if (samples <= 0) {
        Count(&AudioStreamStats::errors);
        return false;
    }

    if (!gPrimed) {
        gPrebuffer.insert(gPrebuffer.end(), pcm, pcm + samples * kChannels);
        if (gPrebuffer.size() < kPrebufferSamples * kChannels)
            return true;
        gPrimed = true;
        if (gPrebuffer.size() > kMaxQueuedSamples * kChannels) {
            const size_t excess = gPrebuffer.size() - kMaxQueuedSamples * kChannels;
            gPrebuffer.erase(gPrebuffer.begin(), gPrebuffer.begin() + excess);
            Count(&AudioStreamStats::dropped);
        }
        const bool ok = SubmitStereoPcm16(gPrebuffer.data(), gPrebuffer.size() / kChannels, 100);
        gPrebuffer.clear();
        return ok;
    }

    return SubmitStereoPcm16(pcm, static_cast<size_t>(samples), 100);
}

void HandlePacket(const Packet& packet)
{
    if (packet.bytes.empty())
        return;
    const unsigned char* data = packet.bytes.data();
    const int length = static_cast<int>(packet.bytes.size());
    const int frame = opus_packet_get_nb_samples(data, length, kRate);
    if (frame <= 0 || frame > kMaxFrame) {
        Count(&AudioStreamStats::errors);
        return;
    }

    if (gHaveSequence) {
        const int gap = static_cast<int16_t>(packet.sequence - gNextSequence);
        if (gap < 0) {
            Count(&AudioStreamStats::dropped);
            return;
        }
        if (gap > 0 && gap <= kMaxConceal) {
            for (int i = 0; i < gap; ++i) {
                if (i == gap - 1)
                    DecodeFrame(data, length, frame, true);
                else
                    DecodeFrame(nullptr, 0, gLastFrame, false);
                Count(&AudioStreamStats::concealed);
            }
        }
    }

    gHaveSequence = true;
    gNextSequence = static_cast<uint16_t>(packet.sequence + 1);
    gLastFrame = frame;
    if (DecodeFrame(data, length, frame, false))
        Count(&AudioStreamStats::decoded);
}

void* AudioWorker(void*)
{
    for (;;) {
        Packet packet;
        bool havePacket = false;
        pthread_mutex_lock(&gLock);
        if (gStopping) {
            pthread_mutex_unlock(&gLock);
            break;
        }
        if (!gPackets.empty()) {
            packet = std::move(gPackets.front());
            const int queuedSamples = opus_packet_get_nb_samples(packet.bytes.data(),
                static_cast<opus_int32>(packet.bytes.size()), kRate);
            if (queuedSamples > 0 && static_cast<size_t>(queuedSamples) <= gQueuedSamples)
                gQueuedSamples -= static_cast<size_t>(queuedSamples);
            gPackets.pop_front();
            havePacket = true;
        }
        pthread_mutex_unlock(&gLock);

        if (havePacket)
            HandlePacket(packet);
        else
            SleepMilliseconds(5);
    }
    return nullptr;
}
}

bool AudioStreamStart(std::string& error)
{
    if (gThreadReady)
        return true;
    int opusError = OPUS_OK;
    gDecoder = opus_decoder_create(kRate, kChannels, &opusError);
    if (!gDecoder || opusError != OPUS_OK) {
        error = "creating the Opus decoder failed";
        if (gDecoder) {
            opus_decoder_destroy(gDecoder);
            gDecoder = nullptr;
        }
        return false;
    }
    if (!OpenAudioOutput()) {
        error = "opening the XSDK audio output failed";
        opus_decoder_destroy(gDecoder);
        gDecoder = nullptr;
        return false;
    }
    if (pthread_mutex_init(&gLock, nullptr) != 0) {
        error = "initializing the audio packet lock failed";
        CloseAudioOutput();
        opus_decoder_destroy(gDecoder);
        gDecoder = nullptr;
        return false;
    }
    gLockReady = true;
    gStopping = false;
    gPrimed = false;
    gHaveSequence = false;
    gNextSequence = 0;
    gLastFrame = kRate / 50;
    gPackets.clear();
    gQueuedSamples = 0;
    gPrebuffer.clear();
    std::memset(&gStats, 0, sizeof(gStats));
    if (pthread_create(&gThread, nullptr, AudioWorker, nullptr) != 0) {
        error = "creating the Opus audio worker failed";
        pthread_mutex_destroy(&gLock);
        gLockReady = false;
        CloseAudioOutput();
        opus_decoder_destroy(gDecoder);
        gDecoder = nullptr;
        return false;
    }
    gThreadReady = true;
    return true;
}

void AudioStreamPacket(const unsigned char* payload, size_t length, uint16_t sequence)
{
    if (!gThreadReady || !payload || !length || length > 1500)
        return;
    const int samples = opus_packet_get_nb_samples(payload, static_cast<opus_int32>(length), kRate);
    if (samples <= 0 || samples > kMaxFrame)
        return;
    Packet packet;
    packet.bytes.assign(payload, payload + length);
    packet.sequence = sequence;
    pthread_mutex_lock(&gLock);
    ++gStats.packets;
    gQueuedSamples += static_cast<size_t>(samples);
    gPackets.push_back(std::move(packet));
    while (!gPackets.empty() && (gPackets.size() > kMaxPackets ||
           gQueuedSamples > kMaxQueuedSamples)) {
        const int droppedSamples = opus_packet_get_nb_samples(gPackets.front().bytes.data(),
            static_cast<opus_int32>(gPackets.front().bytes.size()), kRate);
        if (droppedSamples > 0 && static_cast<size_t>(droppedSamples) <= gQueuedSamples)
            gQueuedSamples -= static_cast<size_t>(droppedSamples);
        gPackets.pop_front();
        ++gStats.dropped;
    }
    const uint32_t queuedMs = static_cast<uint32_t>(gQueuedSamples * 1000 / kRate);
    if (queuedMs > gStats.queuedMsMax)
        gStats.queuedMsMax = queuedMs;
    pthread_mutex_unlock(&gLock);
}

AudioStreamStats AudioStreamGetStats()
{
    AudioStreamStats copy{};
    if (!gLockReady)
        return copy;
    pthread_mutex_lock(&gLock);
    copy = gStats;
    gStats.queuedMsMax = static_cast<uint32_t>(gQueuedSamples * 1000 / kRate);
    pthread_mutex_unlock(&gLock);
    return copy;
}

void AudioStreamStop()
{
    if (!gThreadReady)
        return;
    pthread_mutex_lock(&gLock);
    gStopping = true;
    pthread_mutex_unlock(&gLock);
    pthread_join(gThread, nullptr);
    gThreadReady = false;
    CloseAudioOutput();
    if (gDecoder) {
        opus_decoder_destroy(gDecoder);
        gDecoder = nullptr;
    }
    pthread_mutex_lock(&gLock);
    gPackets.clear();
    gQueuedSamples = 0;
    pthread_mutex_unlock(&gLock);
    pthread_mutex_destroy(&gLock);
    gLockReady = false;
    gPrebuffer.clear();
}

} // namespace XenonNowXsdk
