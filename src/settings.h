#pragma once
#include <string>

// 1 shows the developer rows on the settings screen (Record next game, Decoder benchmark) and turns on the two-stick
// screenshot shortcut. Set it to 0 for a release
// build: the rows, the recording, the benchmark menu action and the screenshots all go away.
#ifndef GFN_DEVELOPER_OPTIONS
#define GFN_DEVELOPER_OPTIONS 1
#endif

// The H.264 deblocking filter smooths the edges between blocks but costs decoding time. Auto skips it while the decoder
// is behind and turns it back on once it has caught up.
enum Deblocking { DEBLOCK_OFF, DEBLOCK_ON, DEBLOCK_AUTO };

// The stream's size: 960x544 decodes fastest, 1920x1080 is sharpest but more than twice the pixels of 1280x720
enum Resolution { RES_544, RES_720, RES_1080, RESOLUTION_COUNT };
extern const int RESOLUTION_WIDTH[RESOLUTION_COUNT], RESOLUTION_HEIGHT[RESOLUTION_COUNT];

// Decoder threads Settings offers: 5 and 6 share the first core with drawing and sound and aren't faster, so only
// developer builds offer them (for the benchmark)
#if GFN_DEVELOPER_OPTIONS
#define MAX_DECODE_THREAD_CHOICE 6
#else
#define MAX_DECODE_THREAD_CHOICE 4
#endif

// Stream settings, kept in game:\settings.txt as name=value lines
struct Settings {
	int resolution;     // a Resolution
	int deblocking;     // a Deblocking value
	int fps;            // 30, or 60 (the console can't decode 60 fps fast enough yet)
	int maxKbps;        // the most bandwidth the stream may use
	int decodeThreads;  // FFmpeg slice threads, 1 to MAX_DECODE_THREAD_CHOICE (StreamSlices: slices per picture)
	bool record;        // developer option: both sticks in a game save 20 s of video in game:\record.avc
	bool screenshots;   // developer option: both sticks save a screenshot in game:\screenshots
	bool checkUpdates;  // look for a newer release on GitHub at startup (updates still only install when chosen)
	bool detailedLog;   // network, decoder and input stats in the log every 5 seconds while streaming
	bool useProxy;      // send GeForce NOW's API requests through proxy (http.h, HttpSetProxy)
	bool streamProxy;   // route WebRTC UDP media through the SOCKS5 proxy's UDP relay
	std::string proxy;  // [http:// or socks5://][user:password@]host:port, typed into settings.txt
	// The server region games start on, a name from the provider's list (catalog.h, Region); empty is Auto: the
	// provider's own CloudMatch picks the nearest. serverProvider is whose list it came from (NVIDIA, ABYA...), so
	// another login's games go back to Auto.
	std::string server, serverProvider;
};

// Points HttpSetProxy at the proxy the settings choose (none when it's off or empty). SettingsLoad and SettingsSave do
// it themselves. False when the address can't be used; error says why.
bool SettingsApplyProxy(const Settings& settings, std::string& error);

// The saved settings, or the defaults for anything missing
Settings SettingsLoad();
bool SettingsSave(const Settings& settings);

// The choices for maxKbps, in the order the settings screen steps through them
extern const int BITRATE_CHOICES[];
extern const int BITRATE_CHOICE_COUNT;

// Slices the server cuts each picture into: two per decoder thread, which take the next one as each finishes, so a
// thread with light slices (sky, a HUD) or on a busy core takes fewer instead of the picture waiting for it
inline int StreamSlices(const Settings& s) {
	return s.decodeThreads > 1 && s.decodeThreads <= 6 ? 2 * s.decodeThreads : 1;
}
