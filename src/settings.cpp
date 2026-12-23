#include "settings.h"
#if defined(XENONNOW_XSDK)
#include "../xsdk/platform_legacy_xsdk.h"
#else
#include "platform.h"
#endif
#include "http.h"
#include <stdlib.h>
#include <stdio.h>
#if !defined(_MSC_VER)
#define _snprintf snprintf
#endif

const int RESOLUTION_WIDTH[RESOLUTION_COUNT] = { 960, 1280, 1920 };
const int RESOLUTION_HEIGHT[RESOLUTION_COUNT] = { 544, 720, 1080 };
const int BITRATE_CHOICES[] = { 1000, 2000, 3000, 5000, 8000, 12000, 15000 };
const int BITRATE_CHOICE_COUNT = sizeof(BITRATE_CHOICES) / sizeof(BITRATE_CHOICES[0]);

namespace {

const char* PATH = "game:\\settings.txt";

// The value after "name=" on its own line, or empty
std::string Value(const std::string& text, const char* name) {
	std::string key = std::string(name) + "=";
	size_t at = 0;
	while (at < text.size()) {
		size_t end = text.find('\n', at);
		if (end == std::string::npos)
			end = text.size();
		std::string line = text.substr(at, end - at);
		while (!line.empty() && (line[line.size() - 1] == '\r' || line[line.size() - 1] == ' '))
			line.erase(line.size() - 1);
		if (line.compare(0, key.size(), key) == 0)
			return line.substr(key.size());
		at = end + 1;
	}
	return std::string();
}

}  // namespace

Settings SettingsLoad() {
	Settings s;
	// Before the settings screen these were files next to default.xex
	std::string flag;
	s.resolution = RES_720;    // sharper than 960x544, and four decoder threads keep up with it
	s.deblocking = ReadFileString("game:\\fastdecode.txt", flag) ? DEBLOCK_OFF : DEBLOCK_AUTO;
	s.record = ReadFileString("game:\\record.txt", flag);
	s.decodeThreads = 4;    // the second and third cores: fastest, and leaves the first to drawing and sound
	if (ReadFileString("game:\\decodethreads.txt", flag) && atoi(flag.c_str()) >= 1 &&
		atoi(flag.c_str()) <= MAX_DECODE_THREAD_CHOICE)
		s.decodeThreads = atoi(flag.c_str());
	s.maxKbps = 8000;
	s.fps = 30;
	s.checkUpdates = true;
	s.detailedLog = false;    // off until someone needs it for a bug report
	s.screenshots = true;
	s.useProxy = false;
	s.streamProxy = false;
	std::string text, proxyError;
	if (!ReadFileString(PATH, text)) {
		SettingsApplyProxy(s, proxyError);
		return s;
	}
	std::string value = Value(text, "resolution");
	for (int r = 0; r < RESOLUTION_COUNT; r++) {
		char name[16];
		_snprintf(name, sizeof(name), "%dx%d", RESOLUTION_WIDTH[r], RESOLUTION_HEIGHT[r]);
		name[sizeof(name) - 1] = 0;
		if (value == name)
			s.resolution = r;
	}
	// "on" was saved before Auto existed, when it was the default: those players get Auto, and "always" is On now
	value = Value(text, "deblocking");
	if (value == "off")
		s.deblocking = DEBLOCK_OFF;
	else if (value == "always")
		s.deblocking = DEBLOCK_ON;
	value = Value(text, "fps");
	if (value == "60")
		s.fps = 60;
	value = Value(text, "decode_threads");
	if (value.size() == 1 && value[0] >= '1' && value[0] <= '0' + MAX_DECODE_THREAD_CHOICE)
		s.decodeThreads = atoi(value.c_str());
	value = Value(text, "record");
	if (!value.empty())
		s.record = value == "on";
	value = Value(text, "screenshots");
	if (!value.empty())
		s.screenshots = value != "off";
	value = Value(text, "update_check");
	if (!value.empty())
		s.checkUpdates = value != "off";
	value = Value(text, "detailed_log");
	if (!value.empty())
		s.detailedLog = value == "on";
	s.server = Value(text, "server");
	s.serverProvider = Value(text, "server_provider");
	s.proxy = Value(text, "proxy");
	// A proxy= line added by hand is used unless the settings screen turned it off
	s.useProxy = !s.proxy.empty() && Value(text, "proxy_on") != "off";
	s.streamProxy = Value(text, "stream_proxy_on") == "on";
	value = Value(text, "max_kbps");
	int kbps = atoi(value.c_str());
	for (int i = 0; i < BITRATE_CHOICE_COUNT; i++)
		if (kbps == BITRATE_CHOICES[i])
			s.maxKbps = kbps;
#if !GFN_DEVELOPER_OPTIONS
	s.record = false;
	s.screenshots = false;
#endif
	SettingsApplyProxy(s, proxyError);
	return s;
}

bool SettingsApplyProxy(const Settings& s, std::string& error) {
	error.clear();
	if (!HttpSetProxy(s.useProxy ? s.proxy : std::string(), error)) {
		Log("API proxy: %s can't be used: %s", s.proxy.find('@') == std::string::npos ? s.proxy.c_str() : "the address",
			error.c_str());
		return false;
	}
	return true;
}

bool SettingsSave(const Settings& s) {
	char text[256];
	_snprintf(text, sizeof(text), "resolution=%s\r\ndeblocking=%s\r\nfps=%d\r\nmax_kbps=%d\r\ndecode_threads=%d\r\n"
		"record=%s\r\nscreenshots=%s\r\nupdate_check=%s\r\ndetailed_log=%s\r\n", s.resolution == RES_1080 ? "1920x1080" :
		s.resolution == RES_720 ? "1280x720" : "960x544",
		s.deblocking == DEBLOCK_OFF ? "off" : s.deblocking == DEBLOCK_ON ? "always" : "auto", s.fps,
		s.maxKbps, s.decodeThreads, s.record ? "on" : "off", s.screenshots ? "on" : "off", s.checkUpdates ? "on" : "off",
		s.detailedLog ? "on" : "off");
	text[sizeof(text) - 1] = 0;
	// Kept even while it's off, so turning it back on finds it
	std::string all = std::string(text) + "proxy_on=" + (s.useProxy ? "on" : "off") + "\r\nstream_proxy_on=" +
		(s.streamProxy ? "on" : "off") + "\r\nproxy=" + s.proxy + "\r\n" +
		"server=" + s.server + "\r\nserver_provider=" + s.serverProvider + "\r\n";
	std::string proxyError;
	SettingsApplyProxy(s, proxyError);
	if (!WriteFileString(PATH, all))
		return false;
	// settings.txt now holds what these files used to switch
	DeleteFileA("game:\\hd.txt");
	DeleteFileA("game:\\fastdecode.txt");
	DeleteFileA("game:\\novmx.txt");    // VMX is always on now
	DeleteFileA("game:\\record.txt");
	DeleteFileA("game:\\decodethreads.txt");
	return true;
}
