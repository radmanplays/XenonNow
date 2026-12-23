#pragma once
#if defined(XENONNOW_XSDK)
#include "../xsdk/platform_legacy_xsdk.h"
#else
#include "platform.h"
#endif
#include "settings.h"
#include <string>

// H.264 from the stream to pictures: RTP depacketizing (RFC 6184) on the network thread, FFmpeg decoding on a thread
// of its own, and the newest picture handed to the renderer.
// Uses the decoder settings: deblocking, decoder threads, VMX and recording
bool VideoStart(std::string& error, const Settings& settings);
void VideoStop();
// Decodes game:\record.avc (made with the Record setting during a stream) in plain C and with VMX on one to six slice
// threads, logs the speed and a checksum of the pictures; returns a one line summary
std::string VideoBenchmark();

// Network thread: one decrypted RTP payload of the video stream
void VideoPacket(const unsigned char* payload, size_t length, uint16_t seq, uint32_t timestamp, bool marker);

// Network thread: true until the first keyframe, and after a damaged or skipped picture until the next one
bool VideoWaitingForKeyframe();
void VideoStartRecording();    // with the Record setting on: record from the next keyframe (developer builds)

struct VideoStats {
	unsigned int accessUnits, keyframes, decoded, dropped, lostPackets, decodeErrors;
	unsigned int droppedWaiting, droppedQueue, damaged;   // dropped before the first keyframe, dropped with the queue
	                                                      // full, decoded with a packet missing
	unsigned int decodeMsTotal, decodeMsMax;
	unsigned int shown, notShown;   // pictures put on screen, and decoded ones skipped over
	unsigned int showGapMs;         // longest time without a new picture since the last VideoGetStats
	// Since the last VideoGetStats: time from a picture's last packet to the screen, the longest wait between pictures
	// arriving from the network, the slowest decode, and the deepest the decode queue got
	unsigned int latencyMsTotal, latencyCount, latencyMsMax;
	unsigned int arriveGapMs, windowDecodeMs, windowQueueMax;
	unsigned int slicesMin, slicesMax;    // slices per picture
	unsigned int renderMs;          // the renderer's slowest frame since the last VideoGetStats
	unsigned int unfiltered;        // pictures decoded without deblocking because the decoder was behind (Auto)
	unsigned int deblockRefreshes;  // keyframes asked for to clear what skipping deblocking left (Auto)
	// The picture that ended the longest gap on screen since the last VideoGetStats: how long after the previous shown
	// picture it arrived, how long it waited for the decoder, the decode, the copy out, and the wait for the renderer
	unsigned int gapArriveMs, gapQueueMs, gapDecodeMs, gapStoreMs, gapShowMs;
	unsigned int gapSliceBytes[4];  // and the sizes of its first four slices
	bool gapKey;
	unsigned int gapAtMs;           // when the gap ended, in ms after the previous VideoGetStats
	int width, height;
};
VideoStats VideoGetStats();

// Render thread: the next decoded picture after number "after" in YUV 4:2:0, valid until VideoUnlockFrame. Pictures
// come in order, one per call, unless the renderer has fallen more than two behind.
struct VideoFrame {
	int width, height;
	const unsigned char* planes[3];
	int pitches[3];
	unsigned int number;    // counts up with every new picture
	bool fullRange;         // 0-255 levels instead of video levels (16-235)
	bool bt601;             // BT.601 colour matrix instead of BT.709
};
bool VideoLockFrame(VideoFrame& frame, unsigned int after);
// Render thread: how long a whole frame took, Present included
void VideoNoteRender(unsigned int ms);
void VideoUnlockFrame();
