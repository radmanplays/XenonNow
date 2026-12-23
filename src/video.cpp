// RTP H.264 depacketizing and decoding with XBMC-360's C89 port of FFmpeg 1.2 (LGPL-2.1)
#include "video.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <deque>
#include <vector>

#define __STDC_CONSTANT_MACROS
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
#include <libavutil/crc.h>
extern AVCodec ff_h264_decoder;
// The Xbox port of pthreads-win32 has to be initialised once before FFmpeg starts its threads (its README.Xbox)
int ptw32_processInitialize(void);

// The XDK pthreads-win32 build needed debug monitor stubs; XSDK uses native POSIX pthreads instead.
#if !defined(XENONNOW_XSDK)
HRESULT DmGetThreadContext(DWORD, PVOID) { return E_FAIL; }
HRESULT DmSetThreadContext(DWORD, PVOID) { return E_FAIL; }
#endif
}

// tools/xbmc360-pthreads-affinity.patch: which hardware thread the next pthread goes to
extern "C" volatile long gfn_pthread_next;
extern "C" int ff_gfn_slice_contexts;    // h264.c (tools/xbmc360-h264-slice-batches.patch)

namespace {

// FFmpeg's slice threads, on hardware threads 4 and 5 (the third core) and 3, then 2, 1 and 0 where they share with the
// app's own threads (see tools/xbmc360-pthreads-affinity.patch).
// GeForce NOW encodes as many slices per picture as there are decoder threads (gfn.cpp asks for them), so the threads
// share every picture: it's done sooner and handed out at once, with no frames of delay. The Decoder threads setting at
// 1 decodes on a single thread, on the third core.
const int DECODE_THREADS = 4;
const int MAX_DECODE_THREADS = 6;
int decodeThreads;
// About a quarter second at 30 fps: a slow keyframe must not push the next pictures out
const size_t MAX_QUEUE = 8;
// Decoded pictures waiting to be shown: a burst plays out one per screen refresh instead of being skipped
const int BUFFERS = 5;
// Further behind than this, the renderer jumps ahead to keep the delay down
const unsigned int MAX_BACKLOG = 1;
// Deblocking on Auto: with this many pictures waiting behind the one being decoded, it's skipped (about a fifth of the
// decoding time), and it comes back after this many pictures in a row with none waiting. The pictures in between are a
// little blockier, and as they're references the next ones are too: the small differences from what the server
// encoded add up, into red or green smears where the picture holds still. So a keyframe is asked for when filtering
// comes back, and every DEBLOCK_REFRESH_MS through a long skip, but never more often than DEBLOCK_REFRESH_GAP_MS: a
// keyframe is big and slow to decode, and asking for many would put the decoder further behind.
const size_t DEBLOCK_SKIP_BACKLOG = 2;
const int DEBLOCK_CALM_PICTURES = 30;
const DWORD DEBLOCK_REFRESH_MS = 5000;
const DWORD DEBLOCK_REFRESH_GAP_MS = 3000;
int deblockMode;
bool deblockSkipping;
int deblockCalm;
DWORD deblockSkipSince, deblockRefreshAt;
volatile bool refreshWanted;    // set by the decoder thread, cleared by the network thread when a keyframe arrives

const int TRACKED_SLICES = 4;

struct AccessUnit {
	std::vector<unsigned char> data;
	bool key;
	DWORD arrived;
	unsigned int sliceBytes[TRACKED_SLICES];
};

// Depacketizer state, network thread only
std::vector<unsigned char> au;
uint32_t auTimestamp;
bool auBroken, auKey, fuActive, haveSeq, waitKeyframe, needKeyframe;
int auSlices;    // slice NAL units in the picture being assembled
size_t auNalStart, auSliceStarts[TRACKED_SLICES + 1];
uint16_t nextSeq;

// Shared between the threads
CRITICAL_SECTION lock;
HANDLE wakeDecoder;
HANDLE decoderThread;
volatile bool stopping;
std::deque<AccessUnit*> queue;
VideoStats stats;

// Decoded pictures, numbered in decoding order (0 while empty or being written). The decoder overwrites the oldest
// one the renderer isn't reading.
unsigned char* buffers[BUFFERS];
unsigned int numbers[BUFFERS];
DWORD arrivals[BUFFERS];    // when each picture's last packet came in
DWORD decodeStarts[BUFFERS], decodeEnds[BUFFERS], storedAt[BUFFERS];    // for the gap breakdown in VideoStats
unsigned int storedSliceBytes[BUFFERS][TRACKED_SLICES];
bool storedKey[BUFFERS];
DWORD lastShown, lastArrival, lastShownArrival, lastStatsCall;
int bufferWidth, bufferHeight;
int newest = -1, reading = -1;
// The stream's colour signalling, from the decoder
bool fullRange, bt601, colourLogged;
unsigned int pictureNumber;

AVCodecContext* context;
AVFrame* picture;

// Recorder: with the Record setting on, clicking both sticks in a game (VideoStartRecording) asks for a keyframe, and
// the access units from it on are kept in memory as [length, 4 bytes big endian][Annex B data] and written to
// game:\record.avc once complete. The benchmark decodes that file. Waiting for the click leaves out the lobby and
// loading screens, which hardly exercise the decoder.
const unsigned int RECORD_UNITS = 600;    // 20 seconds at 30 fps
const char* const RECORD_PATH = "game:\\record.avc";
bool recording;
volatile bool recordArmed;    // both sticks clicked: record from the next keyframe on
std::vector<unsigned char> recorded;
unsigned int recordedUnits;

void SaveRecording();

void RecordAccessUnit() {
	if (!recording || !recordArmed || recordedUnits >= RECORD_UNITS || (!recordedUnits && !auKey))
		return;
	size_t length = au.size(), at = recorded.size();
	recorded.resize(at + 4 + length);
	recorded[at] = (unsigned char)(length >> 24);
	recorded[at + 1] = (unsigned char)(length >> 16);
	recorded[at + 2] = (unsigned char)(length >> 8);
	recorded[at + 3] = (unsigned char)length;
	memcpy(&recorded[at + 4], &au[0], length);
	if (++recordedUnits == RECORD_UNITS)
		SaveRecording();
}

struct Recording {
	std::string data;
	unsigned int units;
};

DWORD WINAPI WriteRecording(LPVOID parameter) {
	Recording* r = (Recording*)parameter;
	bool ok = WriteFileString(RECORD_PATH, r->data);
	if (ok) {
		// Record keeps one clip: turned off once it's saved, as the next game would replace it. Not when the game
		// starts, so a game that fails to start or is quit before the sticks are clicked doesn't use it up.
		Settings saved = SettingsLoad();
		saved.record = false;
		SettingsSave(saved);
	}
	Log("Video: %s %u access units (%u KB) to %s", ok ? "recorded" : "failed to record", r->units,
		(unsigned)(r->data.size() / 1024), RECORD_PATH);
	delete r;
	return 0;
}

// Written once there are enough access units (or when the stream stops), on a thread of its own: writing megabytes
// to USB would stall the network thread
void SaveRecording() {
	if (recorded.empty())
		return;
	Recording* r = new Recording;
	r->data.assign((const char*)&recorded[0], recorded.size());
	r->units = recordedUnits;
	std::vector<unsigned char>().swap(recorded);
	recording = false;
	HANDLE thread = CreateThread(nullptr, 64 * 1024, WriteRecording, r, CREATE_SUSPENDED, nullptr);
	XSetThreadProcessor(thread, 3);
	ResumeThread(thread);
	CloseHandle(thread);
}

void AppendStartCode() {
	static const unsigned char code[4] = { 0, 0, 0, 1 };
	auNalStart = au.size();
	au.insert(au.end(), code, code + 4);
}

void NoteNal(unsigned char header) {
	unsigned int type = header & 0x1F;
	if (type == 1 || type == 5) {
		if (auSlices <= TRACKED_SLICES)
			auSliceStarts[auSlices] = auNalStart;
		auSlices++;
	} else if (auSlices && auSlices <= TRACKED_SLICES) {
		auSliceStarts[auSlices] = auNalStart;    // a slice ends where the next NAL unit starts
	}
	if (type == 5 || type == 7)
		auKey = true;
}

void FinishAccessUnit() {
	if (au.empty())
		return;
	RecordAccessUnit();
	EnterCriticalSection(&lock);
	stats.accessUnits++;
	if ((unsigned int)auSlices > stats.slicesMax)
		stats.slicesMax = auSlices;
	if (!stats.slicesMin || (auSlices && (unsigned int)auSlices < stats.slicesMin))
		stats.slicesMin = auSlices;
	DWORD now = Ms();
	if (lastArrival && now - lastArrival > stats.arriveGapMs)
		stats.arriveGapMs = now - lastArrival;
	lastArrival = now;
	// Until the first keyframe there's nothing to decode against. After that a damaged or skipped picture is decoded
	// past: FFmpeg conceals the damage, a keyframe is asked for, and the picture keeps moving instead of freezing.
	if (waitKeyframe && !auKey) {
		stats.dropped++;
		stats.droppedWaiting++;
	} else if (queue.size() >= MAX_QUEUE) {
		stats.dropped++;
		stats.droppedQueue++;
		needKeyframe = true;
	} else {
		if (auKey) {
			stats.keyframes++;
			waitKeyframe = false;
			needKeyframe = false;
			refreshWanted = false;
		}
		if (auBroken) {
			stats.damaged++;
			needKeyframe = true;
		}
		AccessUnit* unit = new AccessUnit;
		for (int i = 0; i < TRACKED_SLICES; i++) {
			size_t end = i + 1 < auSlices && i + 1 <= TRACKED_SLICES ? auSliceStarts[i + 1] : au.size();
			unit->sliceBytes[i] = i < auSlices && end > auSliceStarts[i] ? (unsigned int)(end - auSliceStarts[i]) : 0;
		}
		unit->data.swap(au);
		unit->data.resize(unit->data.size() + FF_INPUT_BUFFER_PADDING_SIZE, 0);
		unit->key = auKey;
		unit->arrived = now;
		queue.push_back(unit);
		if (queue.size() > stats.windowQueueMax)
			stats.windowQueueMax = (unsigned int)queue.size();
		SetEvent(wakeDecoder);
	}
	LeaveCriticalSection(&lock);
	au.clear();
	auBroken = auKey = fuActive = false;
	auSlices = 0;
}

void StorePicture(DWORD arrived, DWORD decodeStart, DWORD decodeEnd, const unsigned int* sliceBytes, bool key) {
	int w = context->width, h = context->height;
	if (!colourLogged) {
		colourLogged = true;
		Log("Video: colour range %d (2 = full), matrix %d, primaries %d, transfer %d, %d pictures held back for reordering",
			(int)context->color_range, (int)context->colorspace, (int)context->color_primaries, (int)context->color_trc,
			context->has_b_frames);
		fullRange = context->color_range == AVCOL_RANGE_JPEG || context->pix_fmt == AV_PIX_FMT_YUVJ420P;
		bt601 = context->colorspace == AVCOL_SPC_SMPTE170M || context->colorspace == AVCOL_SPC_BT470BG;
	}
	EnterCriticalSection(&lock);
	if (w != bufferWidth || h != bufferHeight) {
		if (reading >= 0) {
			LeaveCriticalSection(&lock);
			return;    // the renderer still holds a picture of the old size, skip this one
		}
		for (int i = 0; i < BUFFERS; i++) {
			delete[] buffers[i];
			buffers[i] = new unsigned char[w * h * 3 / 2];
			numbers[i] = 0;
		}
		bufferWidth = w;
		bufferHeight = h;
		newest = -1;
		stats.width = w;
		stats.height = h;
		Log("Video: %dx%d", w, h);
	}
	int target = -1;
	for (int i = 0; i < BUFFERS; i++)
		if (i != reading && (target < 0 || numbers[i] < numbers[target]))
			target = i;
	numbers[target] = 0;
	LeaveCriticalSection(&lock);

	unsigned char* out = buffers[target];
	for (int y = 0; y < h; y++)
		memcpy(out + y * w, picture->data[0] + y * picture->linesize[0], w);
	out += w * h;
	for (int plane = 1; plane <= 2; plane++) {
		for (int y = 0; y < h / 2; y++)
			memcpy(out + y * (w / 2), picture->data[plane] + y * picture->linesize[plane], w / 2);
		out += (w / 2) * (h / 2);
	}

	EnterCriticalSection(&lock);
	newest = target;
	numbers[target] = ++pictureNumber;
	arrivals[target] = arrived;
	decodeStarts[target] = decodeStart;
	decodeEnds[target] = decodeEnd;
	storedAt[target] = Ms();
	memcpy(storedSliceBytes[target], sliceBytes, sizeof(storedSliceBytes[target]));
	storedKey[target] = key;
	LeaveCriticalSection(&lock);
}

HANDLE opened;
volatile bool openOk;

DWORD WINAPI DecodeThread(LPVOID codec) {
	// FFmpeg starts its frame threads here, so they begin on this hardware thread and not on the network one
	gfn_pthread_next = 0;    // the decoder threads start on hardware thread 4
	openOk = avcodec_open2(context, (AVCodec*)codec, nullptr) >= 0;
	SetEvent(opened);
	if (!openOk)
		return 0;
	while (!stopping) {
		WaitForSingleObject(wakeDecoder, 100);
		while (!stopping) {
			EnterCriticalSection(&lock);
			AccessUnit* unit = nullptr;
			size_t waiting = 0;
			if (!queue.empty()) {
				unit = queue.front();
				queue.pop_front();
				waiting = queue.size();
			}
			LeaveCriticalSection(&lock);
			if (!unit)
				break;
			// FFmpeg passes skip_loop_filter on to its frame threads with each packet
			if (deblockMode == DEBLOCK_AUTO) {
				DWORD now = Ms();
				bool refresh = false;
				if (!deblockSkipping && waiting >= DEBLOCK_SKIP_BACKLOG) {
					deblockSkipping = true;
					deblockSkipSince = now;
					context->skip_loop_filter = AVDISCARD_ALL;
				} else if (deblockSkipping) {
					deblockCalm = waiting ? 0 : deblockCalm + 1;
					if (deblockCalm >= DEBLOCK_CALM_PICTURES) {
						deblockSkipping = false;
						deblockCalm = 0;
						context->skip_loop_filter = AVDISCARD_DEFAULT;
						refresh = true;
					} else if (now - deblockSkipSince >= DEBLOCK_REFRESH_MS &&
							now - deblockRefreshAt >= DEBLOCK_REFRESH_MS) {
						refresh = true;
					}
				}
				if (refresh && now - deblockRefreshAt >= DEBLOCK_REFRESH_GAP_MS) {
					deblockRefreshAt = now;
					refreshWanted = true;
					EnterCriticalSection(&lock);
					stats.deblockRefreshes++;
					LeaveCriticalSection(&lock);
				}
			}
			AVPacket packet;
			av_init_packet(&packet);
			packet.data = &unit->data[0];
			packet.size = (int)(unit->data.size() - FF_INPUT_BUFFER_PADDING_SIZE);
			if (unit->key)
				packet.flags |= AV_PKT_FLAG_KEY;
			// Frame threads hand pictures out a packet or more later; the arrival time travels with them as the pts
			packet.pts = unit->arrived;
			int gotPicture = 0;
			DWORD start = Ms();
			int result = avcodec_decode_video2(context, picture, &gotPicture, &packet);
			DWORD took = Ms() - start;
			unsigned int slices[TRACKED_SLICES];
			memcpy(slices, unit->sliceBytes, sizeof(slices));
			bool key = unit->key;
			delete unit;
			EnterCriticalSection(&lock);
			stats.decodeMsTotal += took;
			if (took > stats.decodeMsMax)
				stats.decodeMsMax = took;
			if (took > stats.windowDecodeMs)
				stats.windowDecodeMs = took;
			if (deblockSkipping)
				stats.unfiltered++;
			if (result < 0)
				stats.decodeErrors++;
			else if (gotPicture)
				stats.decoded++;
			LeaveCriticalSection(&lock);
			if (result >= 0 && gotPicture)
				StorePicture(picture->pkt_pts != AV_NOPTS_VALUE ? (DWORD)picture->pkt_pts : 0, start, start + took, slices,
					key);
		}
	}
	return 0;
}

}  // namespace

extern "C" int ff_h264_never_reorder;
// vmx/h264qpel_vmx.c: VMX128 decoder functions, always on outside the benchmark
extern "C" int ff_gfn_use_vmx;
extern "C" int ff_h264qpel_vmx_selftest(void);
extern "C" int ff_h264chroma_vmx_selftest(void);
extern "C" int ff_h264deblock_vmx_selftest(void);
extern "C" int ff_h264idct_vmx_selftest(void);

namespace {

void LogCallback(void*, int level, const char* format, va_list args) {
	if (level > AV_LOG_ERROR)
		return;
	char text[256];
	_vsnprintf(text, sizeof(text) - 1, format, args);
	text[sizeof(text) - 1] = 0;
	size_t length = strlen(text);
	while (length && (text[length - 1] == '\n' || text[length - 1] == '\r'))
		text[--length] = 0;
	Log("FFmpeg: %s", text);
}

}  // namespace

namespace {

void InitializeOnce() {
	static bool once = false;
	if (once)
		return;
	once = true;
	ptw32_processInitialize();
	av_log_set_callback(LogCallback);
	ff_h264_never_reorder = 1;
	avcodec_register(&ff_h264_decoder);
	InitializeCriticalSection(&lock);
	wakeDecoder = CreateEvent(NULL, FALSE, FALSE, NULL);
	opened = CreateEvent(NULL, FALSE, FALSE, NULL);
}

// Same decoder settings as a stream with deblocking on: slice threads, so a recording made with N decoder threads
// (N slices per picture) splits each picture the way the stream did. A recording with one slice per picture gains
// nothing from more threads.
AVCodecContext* OpenBenchDecoder(int threads) {
	AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_H264);
	AVCodecContext* c = codec ? avcodec_alloc_context3(codec) : nullptr;
	if (!c)
		return nullptr;
	c->thread_count = threads;
	c->thread_type = threads > 1 ? FF_THREAD_SLICE : 0;
	c->flags2 |= CODEC_FLAG2_FAST;
	gfn_pthread_next = 0;
	if (avcodec_open2(c, codec, nullptr) < 0)
		return nullptr;
	return c;
}

struct BenchPass {
	const std::vector<std::string>* units;
	int threads;
	int contexts;    // slices decoded as one batch: 0 for one per thread
	bool deblock;
	unsigned int pictures, ms, decodeMsMax;
	uint32_t checksum;
	bool ok;
};

// Adds a decoded picture's planes to a running CRC, so different builds can be compared picture for picture
uint32_t ChecksumPicture(uint32_t crc, const AVFrame* f, int w, int h) {
	const AVCRC* table = av_crc_get_table(AV_CRC_32_IEEE_LE);
	for (int plane = 0; plane < 3; plane++) {
		int pw = plane ? (w + 1) / 2 : w, ph = plane ? (h + 1) / 2 : h;
		for (int y = 0; y < ph; y++)
			crc = av_crc(table, crc, f->data[plane] + y * f->linesize[plane], pw);
	}
	return crc;
}

DWORD WINAPI RunBenchPass(LPVOID parameter) {
	BenchPass* pass = (BenchPass*)parameter;
	ff_gfn_slice_contexts = pass->contexts;
	AVCodecContext* c = OpenBenchDecoder(pass->threads);
	if (c && !pass->deblock)
		c->skip_loop_filter = AVDISCARD_ALL;
	AVFrame* f = avcodec_alloc_frame();
	pass->ok = c && f;
	if (!pass->ok)
		return 0;
	std::vector<unsigned char> data;
	size_t count = pass->units->size();
	for (size_t i = 0; i < count; i++) {
		AVPacket packet;
		av_init_packet(&packet);
		const std::string& unit = (*pass->units)[i];
		data.assign(unit.begin(), unit.end());
		data.resize(unit.size() + FF_INPUT_BUFFER_PADDING_SIZE, 0);
		packet.data = &data[0];
		packet.size = (int)unit.size();
		int got = 0;
		DWORD before = Ms();
		int result = avcodec_decode_video2(c, f, &got, &packet);
		DWORD took = Ms() - before;
		pass->ms += took;    // decoding only, not the checksum
		if (took > pass->decodeMsMax)
			pass->decodeMsMax = took;
		if (result >= 0 && got) {
			pass->pictures++;
			pass->checksum = ChecksumPicture(pass->checksum, f, c->width, c->height);
		}
	}
	// The context is left open: the pthreads port can hang closing frame threads (see VideoStop)
	return 0;
}

}  // namespace

std::string VideoBenchmark() {
	InitializeOnce();
	std::string file;
	if (!ReadFileString(RECORD_PATH, file) || file.size() < 8) {
		Log("Bench: no %s, record one first (turn on Record in Settings, then play)", RECORD_PATH);
		return "No recording yet: turn on Record in Settings and play a game first";
	}
	std::vector<std::string> units;
	size_t at = 0;
	while (at + 4 <= file.size()) {
		const unsigned char* p = (const unsigned char*)file.data() + at;
		size_t length = ((size_t)p[0] << 24) | ((size_t)p[1] << 16) | ((size_t)p[2] << 8) | p[3];
		if (at + 4 + length > file.size())
			break;
		units.push_back(file.substr(at + 4, length));
		at += 4 + length;
	}
	// Slices per picture: coded slice NAL units (types 1 and 5) after each Annex B start code
	unsigned int slicesMin = 0, slicesMax = 0;
	for (size_t u = 0; u < units.size(); u++) {
		const std::string& unit = units[u];
		unsigned int slices = 0;
		for (size_t i = 0; i + 3 < unit.size(); i++)
			if (!unit[i] && !unit[i + 1] && unit[i + 2] == 1) {
				int type = unit[i + 3] & 0x1F;
				if (type == 1 || type == 5)
					slices++;
				i += 2;
			}
		if (slices > slicesMax)
			slicesMax = slices;
		if (slices && (!slicesMin || slices < slicesMin))
			slicesMin = slices;
	}
	Log("Bench: %u access units, %u KB, %u-%u slices per picture", (unsigned)units.size(),
		(unsigned)(file.size() / 1024), slicesMin, slicesMax);
	std::string().swap(file);
	int failures = ff_h264qpel_vmx_selftest();
	Log("Bench: VMX luma motion compensation self-test %s (%d differences from C)", failures ? "FAILED" : "passed", failures);
	failures = ff_h264chroma_vmx_selftest();
	Log("Bench: VMX chroma motion compensation self-test %s (%d differences from C)", failures ? "FAILED" : "passed", failures);
	failures = ff_h264deblock_vmx_selftest();
	Log("Bench: VMX deblocking self-test %s (%d differences from C)", failures ? "FAILED" : "passed", failures);
	failures = ff_h264idct_vmx_selftest();
	Log("Bench: VMX IDCT self-test %s (%d differences from C)", failures ? "FAILED" : "passed", failures);
	// Plain C and VMX on one thread (the third core, as 1 decoder thread runs it), then VMX on three slice threads (the
	// third core and half the second), four (all of the second) and six (every hardware thread). The same checksum
	// means the same pictures. With more slices than threads (a recording made since StreamSlices asks for two per
	// thread), "batches of 4" decodes them four at a time as FFmpeg did, and the rest share every slice of a picture
	// out as threads free up.
	const int PASSES = 6;
	int threads[PASSES] = { 1, 1, 4, 4, 5, 6 };
	int vmx[PASSES] = { 0, 1, 1, 1, 1, 1 };
	int contexts[PASSES] = { 0, 0, 0, (int)slicesMax, (int)slicesMax, (int)slicesMax };
	bool deblock[PASSES] = { true, true, true, true, true, true };
	static const char* const names[PASSES] = { "C", "VMX", "4 threads in batches of 4", "4 threads", "5 threads",
		"6 threads" };
	std::string summary = "ms per picture:";
	int saved = ff_gfn_use_vmx;
	for (int i = 0; i < PASSES; i++) {
		BenchPass pass;
		memset(&pass, 0, sizeof(pass));
		pass.units = &units;
		pass.threads = threads[i];
		pass.contexts = contexts[i];
		pass.deblock = deblock[i];
		ff_gfn_use_vmx = vmx[i];
		Log("Bench: %s, %s%s", vmx[i] ? "VMX" : "plain C", names[i], deblock[i] ? "" : ", deblocking off");
		HANDLE thread = CreateThread(nullptr, 256 * 1024, RunBenchPass, &pass, CREATE_SUSPENDED, nullptr);
		XSetThreadProcessor(thread, threads[i] > 1 ? 1 : 4);
		ResumeThread(thread);
		WaitForSingleObject(thread, INFINITE);
		CloseHandle(thread);
		if (!pass.ok) {
			Log("Bench: opening the decoder failed");
			ff_gfn_use_vmx = saved;
			return "Benchmark failed: the decoder didn't open";
		}
		Log("Bench: %d thread%s: %u pictures in %u ms, %u.%u ms each (%u fps), slowest call %u ms, checksum %08x",
			pass.threads, pass.threads > 1 ? "s" : "", pass.pictures, pass.ms,
			pass.pictures ? pass.ms / pass.pictures : 0, pass.pictures ? (pass.ms * 10 / pass.pictures) % 10 : 0,
			pass.ms ? pass.pictures * 1000 / pass.ms : 0, pass.decodeMsMax, pass.checksum);
		char part[64];
		_snprintf(part, sizeof(part), "%s %s %u.%u", i ? "," : "", names[i],
			pass.pictures ? pass.ms / pass.pictures : 0, pass.pictures ? (pass.ms * 10 / pass.pictures) % 10 : 0);
		part[sizeof(part) - 1] = 0;
		summary += part;
	}
	ff_gfn_use_vmx = saved;
	Log("Bench: %s", summary.c_str());
	return summary;
}

bool VideoStart(std::string& error, const Settings& settings) {
	InitializeOnce();
	ff_gfn_use_vmx = 1;
	recording = settings.record;
	recordArmed = false;
	recorded.clear();
	recordedUnits = 0;
	if (recording)
		Log("Video: click both sticks to record %u access units", RECORD_UNITS);
	AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_H264);
	context = codec ? avcodec_alloc_context3(codec) : nullptr;
	picture = avcodec_alloc_frame();
	if (!context || !picture) {
		error = "FFmpeg has no H.264 decoder";
		return false;
	}
	decodeThreads = DECODE_THREADS;
	if (settings.decodeThreads >= 1 && settings.decodeThreads <= MAX_DECODE_THREADS)
		decodeThreads = settings.decodeThreads;
	context->thread_count = decodeThreads;
	ff_gfn_slice_contexts = StreamSlices(settings);    // all of a picture's slices in one batch
	// Slice threads deblock each slice on its own (CODEC_FLAG2_FAST below): the edges where slices meet aren't smoothed
	context->thread_type = decodeThreads > 1 ? FF_THREAD_SLICE : 0;
	context->flags2 |= CODEC_FLAG2_FAST;
	deblockMode = settings.deblocking;
	deblockSkipping = false;
	deblockSkipSince = deblockRefreshAt = 0;
	refreshWanted = false;
	deblockCalm = 0;
	if (deblockMode == DEBLOCK_OFF) {
		context->skip_loop_filter = AVDISCARD_ALL;
		Log("Video: deblocking off");
	} else {
		Log("Video: deblocking %s", deblockMode == DEBLOCK_AUTO ? "on, skipped while the decoder is behind" : "on");
	}
	au.clear();
	auBroken = auKey = fuActive = haveSeq = false;
	waitKeyframe = true;
	needKeyframe = false;
	memset(&stats, 0, sizeof(stats));
	lastShown = lastArrival = lastShownArrival = 0;
	colourLogged = fullRange = bt601 = false;
	stopping = false;
	decoderThread = CreateThread(nullptr, 256 * 1024, DecodeThread, codec, CREATE_SUSPENDED, nullptr);
	// It mostly waits on FFmpeg's threads, so it shares the first core with the renderer and leaves the third to them
	// On a single thread it does the decoding itself, so it gets the third core
	XSetThreadProcessor(decoderThread, decodeThreads > 1 ? 1 : 4);
	// It sleeps while the slice threads work, but when it wakes it must not wait behind the audio, signalling and log
	// threads on its hardware thread: each picture waits for it to hand out the slices and copy the result
	SetThreadPriority(decoderThread, THREAD_PRIORITY_ABOVE_NORMAL);
	ResumeThread(decoderThread);
	WaitForSingleObject(opened, INFINITE);
	if (!openOk) {
		CloseHandle(decoderThread);
		decoderThread = nullptr;
		error = "opening the H.264 decoder failed";
		return false;
	}
	Log("Video: H.264 decoder ready, %d threads", decodeThreads);
	return true;
}

void VideoPacket(const unsigned char* payload, size_t length, uint16_t seq, uint32_t timestamp, bool marker) {
	if (!length)
		return;
	if (haveSeq && seq != nextSeq) {
		EnterCriticalSection(&lock);
		stats.lostPackets += (uint16_t)(seq - nextSeq);
		LeaveCriticalSection(&lock);
		auBroken = true;
	}
	haveSeq = true;
	nextSeq = (uint16_t)(seq + 1);
	if (!au.empty() && timestamp != auTimestamp)
		FinishAccessUnit();
	auTimestamp = timestamp;

	unsigned int type = payload[0] & 0x1F;
	if (type >= 1 && type <= 23) {
		AppendStartCode();
		au.insert(au.end(), payload, payload + length);
		NoteNal(payload[0]);
	} else if (type == 24) {
		size_t at = 1;
		while (at + 2 < length) {
			size_t size = (payload[at] << 8) | payload[at + 1];
			if (!size || at + 2 + size > length)
				break;
			AppendStartCode();
			au.insert(au.end(), payload + at + 2, payload + at + 2 + size);
			NoteNal(payload[at + 2]);
			at += 2 + size;
		}
	} else if (type == 28 && length > 2) {
		unsigned char header = payload[1];
		if (header & 0x80) {
			AppendStartCode();
			unsigned char nal = (unsigned char)((payload[0] & 0xE0) | (header & 0x1F));
			au.push_back(nal);
			NoteNal(nal);
			fuActive = true;
		} else if (!fuActive) {
			auBroken = true;
		}
		if (fuActive)
			au.insert(au.end(), payload + 2, payload + length);
		if (header & 0x40)
			fuActive = false;
	}
	if (marker)
		FinishAccessUnit();
}

void VideoStartRecording() {
	if (!recording || recordArmed)
		return;
	recordArmed = true;
	refreshWanted = true;
	Log("Video: recording %u access units from the next keyframe", RECORD_UNITS);
}

bool VideoWaitingForKeyframe() {
	return waitKeyframe || needKeyframe || refreshWanted;
}

VideoStats VideoGetStats() {
	EnterCriticalSection(&lock);
	VideoStats copy = stats;
	// Peaks and averages per call
	stats.showGapMs = 0;
	stats.latencyMsTotal = stats.latencyCount = stats.latencyMsMax = 0;
	stats.arriveGapMs = stats.windowDecodeMs = stats.windowQueueMax = 0;
	stats.renderMs = 0;
	lastStatsCall = Ms();
	LeaveCriticalSection(&lock);
	return copy;
}

bool VideoLockFrame(VideoFrame& frame, unsigned int after) {
	if (!wakeDecoder)
		return false;
	EnterCriticalSection(&lock);
	// The oldest picture not shown yet, unless that's too far behind the newest
	unsigned int floor = pictureNumber > MAX_BACKLOG ? pictureNumber - MAX_BACKLOG : 1;
	if (floor <= after)
		floor = after + 1;
	int chosen = -1;
	for (int i = 0; i < BUFFERS; i++)
		if (numbers[i] >= floor && (chosen < 0 || numbers[i] < numbers[chosen]))
			chosen = i;
	if (chosen < 0) {
		LeaveCriticalSection(&lock);
		return false;
	}
	DWORD now = Ms();
	stats.shown++;
	if (after && numbers[chosen] > after + 1)
		stats.notShown += numbers[chosen] - after - 1;
	if (lastShown && now - lastShown > stats.showGapMs) {
		stats.showGapMs = now - lastShown;
		DWORD arrived = arrivals[chosen];
		stats.gapArriveMs = arrived && lastShownArrival ? arrived - lastShownArrival : 0;
		stats.gapQueueMs = arrived ? decodeStarts[chosen] - arrived : 0;
		stats.gapDecodeMs = decodeEnds[chosen] - decodeStarts[chosen];
		stats.gapStoreMs = storedAt[chosen] - decodeEnds[chosen];
		stats.gapShowMs = now - storedAt[chosen];
		memcpy(stats.gapSliceBytes, storedSliceBytes[chosen], sizeof(stats.gapSliceBytes));
		stats.gapKey = storedKey[chosen];
		stats.gapAtMs = lastStatsCall ? now - lastStatsCall : 0;
	}
	lastShown = now;
	lastShownArrival = arrivals[chosen];
	if (arrivals[chosen]) {
		DWORD latency = now - arrivals[chosen];
		stats.latencyMsTotal += latency;
		stats.latencyCount++;
		if (latency > stats.latencyMsMax)
			stats.latencyMsMax = latency;
	}
	reading = chosen;
	frame.width = bufferWidth;
	frame.height = bufferHeight;
	frame.number = numbers[chosen];
	frame.fullRange = fullRange;
	frame.bt601 = bt601;
	unsigned char* base = buffers[reading];
	frame.planes[0] = base;
	frame.planes[1] = base + bufferWidth * bufferHeight;
	frame.planes[2] = frame.planes[1] + (bufferWidth / 2) * (bufferHeight / 2);
	frame.pitches[0] = bufferWidth;
	frame.pitches[1] = frame.pitches[2] = bufferWidth / 2;
	LeaveCriticalSection(&lock);
	return true;
}

void VideoNoteRender(unsigned int ms) {
	EnterCriticalSection(&lock);
	if (ms > stats.renderMs)
		stats.renderMs = ms;
	LeaveCriticalSection(&lock);
}

void VideoUnlockFrame() {
	EnterCriticalSection(&lock);
	reading = -1;
	LeaveCriticalSection(&lock);
}

void VideoStop() {
	SaveRecording();
	if (!decoderThread)
		return;
	stopping = true;
	SetEvent(wakeDecoder);
	// FFmpeg's frame threads can block shutting down on the pthreads port, so this never waits for long and leaves the
	// decoder itself alone: XenonNow exits right after a stream
	if (WaitForSingleObject(decoderThread, 2000) != WAIT_OBJECT_0) {
		Log("Video: the decoder didn't stop, leaving it");
		return;
	}
	CloseHandle(decoderThread);
	decoderThread = nullptr;
	EnterCriticalSection(&lock);
	while (!queue.empty()) {
		delete queue.front();
		queue.pop_front();
	}
	LeaveCriticalSection(&lock);
	Log("Video: decoder stopped");
}
