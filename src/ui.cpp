#include "ui.h"
#include "platform.h"
#include "video.h"
#include "settings.h"
#include "overlay.h"
#include "draw.h"
#include "images.h"
#include "qr.h"
#include "update.h"
#include "net.h"
#include <algorithm>
#include <xgraphics.h>
#include <d3dx9.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

// The XenonNow screens, drawn on the GPU (draw.cpp) in the 1920x1080 layout of the Penpot design: the tabs (Home,
// Library, All games, Settings), a game's page, search, the quit question, the sign-in and status screens, and over
// the stream the Back + Start menu, the exit question, the keyboard and the start tip.

namespace {

using namespace Draw;

// The design's colors
const DWORD BG = 0xFF0E0F10, SURFACE = 0xFF17191B, SURFACE2 = 0xFF212427, LINE = 0xFF2E3236;
const DWORD TEXT = 0xFFF2F4F2, MUTED = 0xFF9BA19D, DIM = 0xFF62686A;
const DWORD ACCENT = 0xFF8CDB3F, TEAL = 0xFF2FCF9A, DANGER = 0xFFFF6B7A, WARN = 0xFFFFB547;
const DWORD ON_ACCENT = 0xFF0E0F10, DANGER_BG = 0xFF3A1A1E, ACCENT_BG = 0xFF1E2A16;
const DWORD BUTTON_A = 0xFF5EC26A, BUTTON_B = 0xFFE5534B, BUTTON_X = 0xFF4A8FE7, BUTTON_Y = 0xFFE8B931;

DWORD Alpha(DWORD color, float alpha) {
	return ((DWORD)(alpha * 255 + 0.5f) << 24) | (color & 0x00FFFFFF);
}

struct Vertex { float x, y, u, v; };

D3DDevice* device;
int backWidth = 1280, backHeight = 720;
D3DVertexDeclaration* declaration;
D3DVertexShader* vertexShader;
D3DPixelShader* yuvShader;
D3DTexture* videoTextures[2][3];    // two sets of Y, U, V planes, drawn alternately
int videoWidth, videoHeight, videoSet = -1;
unsigned int videoNumber;
float dt = 1 / 60.0f;               // seconds since the last frame, for the animations

CRITICAL_SECTION stateLock;
char status[320] = "Starting";    // a second line after a newline shows below in smaller text
char codeUrl[200];
std::vector<std::string> providerNames;    // the sign-in screen's logins, under stateLock
bool pickingProvider;                       // the login list shows, under stateLock
volatile bool providerPicked, codeBack;
std::string syncNote;                       // what the last library sync did, under stateLock
std::string connectNote;                    // what the last link did, under stateLock
std::vector<std::string> linkedStores;      // STEAM, UPLAY...: linked to the account, under stateLock
std::string serversOf;                      // whose server regions these are (NVIDIA, ABYA...), under stateLock
std::vector<std::string> servers;           // the regions Server steps through after Auto, under stateLock
std::string linkStore, linkUrl, linkLine;   // the link screen, under stateLock; shown while linkUrl isn't empty
volatile bool linkCancelled;
int providerChoice, providerRecommended;
char code[32];
char playingTitle[128];
DWORD playingSince;

// ---- Menu state (render thread) ----
// The worker waits in UiChooseGame while the render thread runs the menus. The lists are only read while menuActive is
// set, and the worker leaves them alone until menuDone.
volatile bool menuActive;
HANDLE menuDone;
MenuResult menuResult;
const std::vector<Game>* lists[2];  // the library, all games
bool allLoaded;

enum Tab { TAB_HOME, TAB_LIBRARY, TAB_ALL, TAB_SETTINGS, TABS };
const char* const TAB_NAMES[TABS] = { "Home", "Library", "All games", "Settings" };
enum Focus { FOCUS_TABS, FOCUS_CONTENT, FOCUS_SEARCH, FOCUS_KEYBOARD, FOCUS_DETAIL, FOCUS_QUIT, FOCUS_CATEGORIES,
	FOCUS_ROWS, FOCUS_UPDATE, FOCUS_CONNECT };
int tab = TAB_LIBRARY;
Focus focus = FOCUS_CONTENT;
Focus quitFrom;                     // where the quit question came from
int quitRow;                        // 0 stay, 1 quit
int updateRow;                      // the update question: 0 not now, 1 update
int connectRow;                     // Connect account: the store picked
// The stores Connect account offers: the ones GeForce NOW links with a sign-in page
const char* const CONNECT_STORES[] = { "STEAM", "EPIC", "UPLAY", "XBOX", "BATTLENET", "GOG", "GAIJIN" };
const int CONNECT_COUNT = sizeof(CONNECT_STORES) / sizeof(CONNECT_STORES[0]);
Game detailGame;                    // the game whose page is open
bool detailExpanded;                // its whole description is showing
// The store choice next to PLAY, for a game on several stores (detailGame.stores, owned ones first)
size_t detailStore;                 // the chosen one
bool detailOnStore;                 // right of PLAY: the dropdown has the focus
bool detailListOpen;                // its list is open
size_t detailListRow;               // the focused store in the list

// The game left running in the cloud (UiSetRunning): first on Home, RESUME on its page
std::string runningAppId;
Game runningGame;                   // from the lists, its running store first; set in UiChooseGame
bool haveRunningGame;
bool detailConfirmEnd;              // "End <running game>?" after PLAY on another game
int detailConfirmRow;               // 0 cancel, 1 end it and play

// Library and All games: a grid of the games matching the search
const int COLUMNS = 5;
const int TILE_PICTURE = 330;        // the tile pictures' width: about the tile's at 1080p
const float TILE_W = 324, TILE_H = 182, TILE_GAP = 24, GRID_X = 96, GRID_Y = 236, GRID_ROW = TILE_H + 40;
std::string query[2];
std::vector<int> matches[2];        // indexes into lists[i] that match query[i]
const std::vector<Game>* matchedList[2];
size_t matchedSize[2];
std::string matchedQuery[2];
bool matchedOnce[2];
int selected[2];

// Home: rows of games
const int HOME_ROWS = 2 + 10, HOME_MAX = 20;    // continue playing, popular, free to play, RTX ON and eight genres
int homeRow, homeColumn[HOME_ROWS];

// The search keyboard
const char* const SEARCH_KEYS[4] = { "1234567890", "qwertyuiop", "asdfghjkl'", "zxcvbnm-:." };
int keyRow = 1, keyColumn;

// Settings: categories, then the rows of the open one. The developer rows go away with GFN_DEVELOPER_OPTIONS 0.
enum SettingsRowId { ROW_RESOLUTION, ROW_FPS, ROW_BITRATE, ROW_DEBLOCKING, ROW_THREADS, ROW_RECORD, ROW_BENCHMARK,
	ROW_SCREENSHOTS, ROW_SIGN_OUT, ROW_UPDATE, ROW_UPDATE_CHECK, ROW_LOGGING, ROW_PROXY, ROW_SYNC, ROW_CONNECT,
	ROW_SERVER, ROW_STREAM_PROXY };
const SettingsRowId SETTINGS_ROW_IDS[] = { ROW_RESOLUTION, ROW_FPS, ROW_BITRATE, ROW_SERVER, ROW_STREAM_PROXY, ROW_DEBLOCKING, ROW_THREADS,
#if GFN_DEVELOPER_OPTIONS
	ROW_RECORD, ROW_BENCHMARK, ROW_SCREENSHOTS,
#endif
	ROW_CONNECT, ROW_SYNC, ROW_UPDATE, ROW_UPDATE_CHECK, ROW_LOGGING, ROW_PROXY, ROW_SIGN_OUT };
const int SETTINGS_ROWS = sizeof(SETTINGS_ROW_IDS) / sizeof(SETTINGS_ROW_IDS[0]);
const char* const CATEGORIES[3] = { "Stream", "Decoder", "Account" };
int settingsCategory, settingsRow;
Settings settings;

int CategoryOf(SettingsRowId row) {
	return row <= ROW_BITRATE || row == ROW_SERVER || row == ROW_STREAM_PROXY ? 0 : row >= ROW_SIGN_OUT ? 2 : 1;
}

bool DeveloperRow(SettingsRowId row) {
	return row == ROW_RECORD || row == ROW_BENCHMARK || row == ROW_SCREENSHOTS;
}

// Animated values: they move toward their targets each frame
struct Anim {
	float value;
	bool set;
	void To(float target, float speed = 16) {
		if (!set) {
			value = target;
			set = true;
		} else {
			value += (target - value) * (1 - expf(-speed * dt));
		}
	}
	void Jump(float v) { value = v; set = true; }
};
Anim sharpFade, tabX, tabW, gridScroll, ringX, ringY, ringAlpha, homeScroll[HOME_ROWS], homeY, contentFade, detailFade, detailScroll,
	quitFade, updateFade, keyboardSlide, categoryY, keyX, keyY, endFade;

// Held buttons repeat after REPEAT_DELAY_MS, every REPEAT_MS. The triggers page through the game list.
const DWORD REPEAT_DELAY_MS = 400, REPEAT_MS = 70;
const WORD PAGE_UP = 0x0400, PAGE_DOWN = 0x0800;    // bits XInput leaves unused
WORD lastButtons;
DWORD pressedAt, repeatedAt;

const char vsSource[] =
	"struct V { float4 pos : POSITION; float2 uv : TEXCOORD0; };\n"
	"V main(V v) { return v; }\n";

// YUV to RGB with the stream's levels and matrix: c0 = (Y offset, Y scale), c1-c3 = the U and V weights of R, G, B
const char yuvSource[] =
	"sampler y : register(s0);\n"
	"sampler u : register(s1);\n"
	"sampler v : register(s2);\n"
	"float4 levels : register(c0);\n"
	"float4 red : register(c1);\n"
	"float4 green : register(c2);\n"
	"float4 blue : register(c3);\n"
	"float4 main(float2 uv : TEXCOORD0) : COLOR {\n"
	"  float Y = (tex2D(y, uv).r - levels.x) * levels.y;\n"
	"  float2 C = float2(tex2D(u, uv).r - 0.5, tex2D(v, uv).r - 0.5);\n"
	"  return float4(saturate(Y + dot(red.xy, C)), saturate(Y + dot(green.xy, C)), saturate(Y + dot(blue.xy, C)), 1);\n"
	"}\n";

// Shader constants for SetYuvConstants
bool videoFullRange, videoBt601;

void SetYuvConstants() {
	// Video levels put black at 16 and white at 235 (240 for colour)
	float yOffset = videoFullRange ? 0.0f : 16.0f / 255, yScale = videoFullRange ? 1.0f : 255.0f / 219;
	float c = videoFullRange ? 1.0f : 255.0f / 224;
	// R = Y + rv V, G = Y + gu U + gv V, B = Y + bu U
	float rv = videoBt601 ? 1.402f : 1.5748f, gu = videoBt601 ? -0.344136f : -0.187324f;
	float gv = videoBt601 ? -0.714136f : -0.468124f, bu = videoBt601 ? 1.772f : 1.8556f;
	float constants[16] = {
		yOffset, yScale, 0, 0,
		0, rv * c, 0, 0,
		gu * c, gv * c, 0, 0,
		bu * c, 0, 0, 0,
	};
	device->SetPixelShaderConstantF(0, constants, 4);
}

ID3DXBuffer* Compile(const char* source, const char* profile) {
	ID3DXBuffer* code = nullptr;
	ID3DXBuffer* errors = nullptr;
	HRESULT hr = D3DXCompileShader(source, (UINT)strlen(source), nullptr, nullptr, "main", profile, 0, &code, &errors, nullptr);
	if (errors) {
		Log("Shader: %s", (const char*)errors->GetBufferPointer());
		errors->Release();
	}
	return SUCCEEDED(hr) ? code : nullptr;
}

// ---- Pieces shared by the screens ----

// The logo's mark on a 128 unit grid: a short white bar, a green dot in a ring, and a long bar from green to teal
void Mark(float x, float y, float size, DWORD light = TEXT) {
	float k = size / 128;
	Line(x + 22 * k, y + 106 * k, x + 52 * k, y + 72 * k, 22 * k, light, light);
	Ring(x + 98 * k, y + 30 * k, 25 * k, 3 * k, Alpha(ACCENT, 0.35f));
	Circle(x + 98 * k, y + 30 * k, 14 * k, ACCENT);
	Line(x + 22 * k, y + 22 * k, x + 106 * k, y + 106 * k, 24 * k, ACCENT, TEAL);
}

// The mark with XENON NOW beside it, height 52 (the top bar) or 96 (sign-in)
void Logo(float x, float y, bool large) {
	float h = large ? 96.0f : 52.0f;
	Font bold = large ? LOGO_BOLD_LARGE : LOGO_BOLD, light = large ? LOGO_LIGHT_LARGE : LOGO_LIGHT;
	Mark(x, y, h);
	float tx = x + h * 1.22f, ty = y + h * 0.22f;
	float end = Text(tx, ty, bold, "XENON", TEXT, 1);
	Text(end + FontSize(bold) * 0.25f, ty, light, "NOW", ACCENT, 1);
}

float LogoWidth(bool large) {
	float h = large ? 96.0f : 52.0f;
	Font bold = large ? LOGO_BOLD_LARGE : LOGO_BOLD, light = large ? LOGO_LIGHT_LARGE : LOGO_LIGHT;
	return h * 1.22f + TextWidth(bold, "XENON", 1) + FontSize(bold) * 0.25f + TextWidth(light, "NOW", 1);
}

// The dark background with a soft green light in a corner
void Background(float glowX, float glowY) {
	Rect(0, 0, 1920, 1080, BG);
	Shape(Box(glowX, glowY, 1100, 1100, Alpha(0xFF2E5A22, 0.45f), 550).Soft(420));
}

// A controller button: colored circle for A/B/X/Y, a pill for the rest. Returns the x after its label.
float Hint(float x, float y, const char* button, const char* label) {
	DWORD color = 0;
	if (!strcmp(button, "A")) color = BUTTON_A;
	if (!strcmp(button, "B")) color = BUTTON_B;
	if (!strcmp(button, "X")) color = BUTTON_X;
	if (!strcmp(button, "Y")) color = BUTTON_Y;
	float w;
	if (color) {
		Circle(x + 17, y + 17, 17, color);
		TextMiddle(x, y + 17, 34, LABEL_BOLD, button, 0xFFFFFFFF);
		w = 34;
	} else {
		Font font = (unsigned char)button[0] >= 0x80 ? LABEL_BOLD : KEY;
		w = TextWidth(font, button) + 26;
		if (w < 48)
			w = 48;
		Shape(Box(x, y + 2, w, 30, SURFACE2, 15).Outline(2, LINE));
		TextMiddle(x, y + 17, w, font, button, TEXT);
	}
	return Text(x + w + 10, y + 5, BODY, label, MUTED);
}

// A row of hints along the bottom over a dark band: pairs of button and label
void HintBar(const char* const* items, int count, const char* right = nullptr) {
	Rect(0, 1004, 1920, 76, Alpha(BG, 0.94f));
	float x = 96;
	for (int i = 0; i < count * 2; i += 2)
		x = Hint(x, 1024, items[i], items[i + 1]) + 40;
	if (right)
		TextRight(1824, 1030, BODY, right, DIM);
}

// The top bar: logo and tabs, the underline sliding to the current one
void TopBar() {
	Logo(96, 44, false);
	float x = 520, activeX = 0, activeW = 0;
	for (int i = 0; i < TABS; i++) {
		bool on = i == tab;
		Font font = on ? LABEL_BOLD : LABEL;
		float w = TextWidth(font, TAB_NAMES[i]);
		if (on && focus == FOCUS_TABS)
			Shape(Box(x - 20, 40, w + 40, 64, Alpha(SURFACE2, 0.9f), 32).Outline(2, ACCENT));
		Text(x, 54, font, TAB_NAMES[i], on ? TEXT : MUTED);
		if (on) {
			activeX = x;
			activeW = w;
		}
		x += w + 48;
	}
	tabX.To(activeX, 20);
	tabW.To(activeW, 20);
	Rect(tabX.value, 92, tabW.value, 4, ACCENT, 2);
	// A newer release on GitHub: a pill on the right, how to get it in Settings
	std::string update = settings.checkUpdates ? UpdateAvailable() : std::string();
	if (!update.empty()) {
		std::string label = "Update available: v" + update;
		float w = TextWidth(LABEL_BOLD, label.c_str()) + 76, x = 1824 - w;
		Shape(Box(x, 44, w, 56, ACCENT_BG, 28).Outline(2, Alpha(ACCENT, 0.5f)));
		Rect(x + 26, 66, 12, 12, ACCENT, 6);
		TextMiddle(x + 50, 72, w - 74, LABEL_BOLD, label.c_str(), ACCENT);
	}
}

// Two colors for a game without a picture yet, the same for the same title
void ArtColors(const std::string& title, DWORD& a, DWORD& b) {
	static const DWORD pairs[][2] = {
		{ 0xFF2E5C9A, 0xFF7A3FC2 }, { 0xFF5A4A2A, 0xFF1E2A20 }, { 0xFF6A1E1E, 0xFF1A1A1A }, { 0xFFC9B43A, 0xFF2A1E3A },
		{ 0xFF1E5AA8, 0xFFC25A1E }, { 0xFF3A1E4A, 0xFFC23A3A }, { 0xFF1EA88A, 0xFF2A3A6A }, { 0xFF3A6A2A, 0xFF1A2A3A },
		{ 0xFF6A3A1E, 0xFF2A1A3A }, { 0xFF1E3A6A, 0xFF0E1A2A }, { 0xFF5A1E5A, 0xFF1A0E2A }, { 0xFF2A6A6A, 0xFF1A2A2A },
	};
	unsigned int hash = 2166136261u;
	for (size_t i = 0; i < title.size(); i++)
		hash = (hash ^ (unsigned char)title[i]) * 16777619u;
	const DWORD* pair = pairs[hash % (sizeof(pairs) / sizeof(pairs[0]))];
	a = pair[0];
	b = pair[1];
}

DWORD Darker(DWORD c, float f) {
	DWORD r = (DWORD)(((c >> 16) & 255) * f), g = (DWORD)(((c >> 8) & 255) * f), b = (DWORD)((c & 255) * f);
	return 0xFF000000 | (r << 16) | (g << 8) | b;
}

// The store's name as people know it
std::string StoreName(const std::string& store) {
	static const char* const names[][2] = {
		{ "STEAM", "Steam" }, { "EPIC", "Epic Games Store" }, { "EGS", "Epic Games Store" }, { "UBISOFT", "Ubisoft" },
		{ "UPLAY", "Ubisoft" }, { "EA_APP", "EA app" }, { "ORIGIN", "EA app" }, { "XBOX", "Xbox" }, { "GOG", "GOG" },
		{ "BATTLENET", "Battle.net" }, { "MICROSOFT", "Microsoft Store" }, { "UNKNOWN", "" }, { "NONE", "" },
	};
	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
		if (store == names[i][0])
			return names[i][1];
	std::string out = store;
	for (size_t i = 1; i < out.size(); i++)
		out[i] = (char)tolower((unsigned char)out[i]);
	return out;
}

std::string StoreChip(const std::string& store) {
	std::string name = StoreName(store);
	return name == "Epic Games Store" ? "Epic" : name;
}

// A spinner: a short arc going round
void Spinner(float cx, float cy, float r) {
	Ring(cx, cy, r, 4, LINE);
	float a = (Ms() % 1000) / 1000.0f * 6.2831853f;
	for (int i = 0; i < 6; i++) {
		float a0 = a + i * 0.25f, a1 = a0 + 0.25f;
		Line(cx + r * cosf(a0), cy + r * sinf(a0), cx + r * cosf(a1), cy + r * sinf(a1), 4, ACCENT, ACCENT);
	}
}

void Toggle(float x, float y, bool on) {
	Rect(x, y, 64, 28, on ? ACCENT : LINE, 14);
	Circle(x + (on ? 49.0f : 15.0f), y + 14, 11, on ? ON_ACCENT : MUTED);
}

// Text broken into lines that fit width
std::vector<std::string> WrapLines(Font font, const std::string& text, float width) {
	std::vector<std::string> lines;
	std::string line;
	size_t at = 0;
	while (at < text.size()) {
		size_t end = text.find(' ', at);
		if (end == std::string::npos)
			end = text.size();
		std::string word = text.substr(at, end - at);
		std::string candidate = line.empty() ? word : line + " " + word;
		if (!line.empty() && TextWidth(font, candidate.c_str()) > width) {
			lines.push_back(line);
			line = word;
		} else {
			line = candidate;
		}
		at = end + 1;
	}
	if (!line.empty())
		lines.push_back(line);
	return lines;
}

// A question in the middle of the screen with two buttons; selected is 0 (the safe one) or 1
void Dialog(const char* title, const char* body, const char* stay, const char* leave, int selected, float fade,
	bool warning, bool positive = false) {
	SetOpacity(fade);
	Rect(0, 0, 1920, 1080, 0xA6000000);
	const float w = 720, h = 330, x = 600, y = 375 + (1 - fade) * 30;
	Shape(Box(x, y + 20, w, h, 0x8C000000, 20).Soft(60));
	Shape(Box(x, y, w, h, SURFACE, 20).Outline(2, LINE));
	if (warning) {
		Circle(x + 76, y + 76, 28, DANGER_BG);
		TextMiddle(x + 48, y + 76, 56, TITLE, "!", DANGER);
	} else {
		Mark(x + 48, y + 48, 56);
	}
	Text(x + 124, y + 52, TITLE, title, TEXT);
	TextWrapped(x + 124, y + 108, w - 172, LABEL, body, MUTED, 30);
	float by = y + h - 104;
	Shape(Box(x + 124, by, 260, 60, SURFACE2, 10).Outline(selected == 0 ? 3.0f : 0.0f, ACCENT));
	TextMiddle(x + 124, by + 30, 260, LABEL_BOLD, stay, TEXT);
	Shape(Box(x + 400, by, 260, 60, positive ? ACCENT_BG : DANGER_BG, 10).Outline(selected == 1 ? 3.0f : 0.0f,
		positive ? ACCENT : DANGER));
	TextMiddle(x + 400, by + 30, 260, LABEL_BOLD, leave, positive ? ACCENT : DANGER);
	SetOpacity(1);
}

// ---- Game tiles ----

// The tile's picture when it has loaded, its colors until then
void TileArt(const Game& game, float x, float y, float w, float h, float radius) {
	D3DTexture* picture = ImagesGet(CatalogImageUrl(game.art, TILE_PICTURE));
	if (picture) {
		float u0, v0, u1, v1;
		Cover(picture, w, h, u0, v0, u1, v1);
		Image(picture, x, y, w, h, radius, u0, v0, u1, v1);
	} else {
		DWORD a, b;
		ArtColors(game.title, a, b);
		Shape(Box(x, y, w, h, a, radius).Diagonal(a, b));
	}
}

// Whether the game is the one left running in the cloud, on any of its stores
bool IsRunning(const Game& game) {
	if (runningAppId.empty())
		return false;
	if (game.appId == runningAppId)
		return true;
	for (size_t s = 0; s < game.stores.size(); s++)
		if (game.stores[s].appId == runningAppId)
			return true;
	return false;
}

void Tile(const Game& game, float x, float y) {
	if (y > 1080 || y + TILE_H < 0 || x > 1920 || x + TILE_W < 0) {
		// Close to the screen: fetch the picture now, so it's there when it scrolls in
		if (y < 1080 + 2 * GRID_ROW && y + TILE_H > -GRID_ROW && x < 1920 + 4 * TILE_W)
			ImagesGet(CatalogImageUrl(game.art, TILE_PICTURE));
		return;
	}
	TileArt(game, x, y, TILE_W, TILE_H, 10);
	Shape(Box(x, y + TILE_H - 90, TILE_W, 90, 0, 10).Vertical(0x00000000, 0xD0000000));
	Text(x + 18, y + TILE_H - 42, TILE, Fit(TILE, game.title, TILE_W - 36).c_str(), TEXT);
	std::string chip = StoreChip(game.store);
	if (!chip.empty()) {
		float w = TextWidth(CHIP, chip.c_str()) + 24;
		Rect(x + TILE_W - 14 - w, y + 14, w, 26, 0x8C000000, 13);
		TextMiddle(x + TILE_W - 14 - w, y + 27, w, CHIP, chip.c_str(), TEXT);
	}
	if (IsRunning(game)) {
		float w = TextWidth(CHIP, "RUNNING") + 24;
		Rect(x + 14, y + 14, w, 26, ACCENT, 13);
		TextMiddle(x + 14, y + 27, w, CHIP, "RUNNING", ON_ACCENT);
	}
}

// The focus ring around the selected tile, sliding between tiles and fading when the focus is elsewhere. The glow goes
// behind the tiles (FocusGlow, which also moves the ring), the outline over them (FocusRing).
// The selected game's big picture is fetched once it has stayed selected a moment, so its page opens sharp
const Game* hovered;
DWORD hoveredSince;

// The game page's picture: only the sharp one is shown, fading in once it's here
const int SHARP_PICTURE = 1920, SHARP_URGENCY = 1;

void Prefetch(const Game* game) {
	if (game != hovered) {
		hovered = game;
		hoveredSince = Ms();
	}
	if (game && Ms() - hoveredSince > 200)
		ImagesGet(CatalogImageUrl(game->hero, SHARP_PICTURE), SHARP_URGENCY);
}

void FocusGlow(float x, float y, bool shown) {
	ringX.To(x, 22);
	ringY.To(y, 22);
	ringAlpha.To(shown ? 1.0f : 0.0f, 14);
	if (ringAlpha.value < 0.02f)
		return;
	SetOpacity(ringAlpha.value);
	Shape(Box(ringX.value - 4, ringY.value - 4, TILE_W + 8, TILE_H + 8, Alpha(ACCENT, 0.5f), 14).Soft(30));
	SetOpacity(1);
}

void FocusRing() {
	if (ringAlpha.value < 0.02f)
		return;
	SetOpacity(ringAlpha.value);
	Shape(Box(ringX.value - 4, ringY.value - 4, TILE_W + 8, TILE_H + 8, 0x00000000, 14).Outline(4, ACCENT));
	SetOpacity(1);
}

// ---- Search ----

std::string Lower(const std::string& s) {
	std::string out = s;
	for (size_t i = 0; i < out.size(); i++)
		out[i] = (char)tolower((unsigned char)out[i]);
	return out;
}

// The games of list i that match its search, refreshed when the list or the search changes
const std::vector<int>& Matches(int i) {
	const std::vector<Game>* list = lists[i];
	size_t size = list ? list->size() : 0;
	if (!matchedOnce[i] || matchedList[i] != list || matchedSize[i] != size || matchedQuery[i] != query[i]) {
		matchedOnce[i] = true;
		matchedList[i] = list;
		matchedSize[i] = size;
		matchedQuery[i] = query[i];
		matches[i].clear();
		std::string needle = Lower(query[i]);
		for (size_t g = 0; g < size; g++)
			if (needle.empty() || Lower((*list)[g].title).find(needle) != std::string::npos)
				matches[i].push_back((int)g);
		if (selected[i] >= (int)matches[i].size())
			selected[i] = matches[i].empty() ? 0 : (int)matches[i].size() - 1;
	}
	return matches[i];
}

void SearchField(int i, float x, float y, float w) {
	bool on = focus == FOCUS_SEARCH || focus == FOCUS_KEYBOARD;
	Shape(Box(x, y, w, 56, SURFACE2, 28).Outline(2, on ? ACCENT : LINE));
	DWORD icon = on ? TEXT : MUTED;
	Ring(x + 32, y + 25, 10, 3, icon);
	Line(x + 39, y + 32, x + 46, y + 39, 3, icon, icon);
	if (query[i].empty() && focus != FOCUS_KEYBOARD) {
		Text(x + 62, y + 14, LABEL, i == 0 ? "Search your library" : "Search all games", DIM);
	} else {
		std::string shown = Fit(LABEL, query[i], w - 220);
		float end = Text(x + 62, y + 14, LABEL, shown.c_str(), TEXT);
		if (focus == FOCUS_KEYBOARD && (Ms() / 500) % 2 == 0)
			Rect(end + 3, y + 14, 2, 28, ACCENT);
	}
	if (!query[i].empty()) {
		char text[32];
		size_t n = Matches(i).size();
		_snprintf(text, sizeof(text), "%u result%s", (unsigned)n, n == 1 ? "" : "s");
		text[sizeof(text) - 1] = 0;
		TextRight(x + w - 24, y + 17, BODY, text, MUTED);
	}
}

void SearchKeyboard() {
	keyboardSlide.To(focus == FOCUS_KEYBOARD ? 0.0f : 1.0f, 18);
	if (keyboardSlide.value > 0.99f)
		return;
	const float kx = 360, kw = 1200, cell = 104, gap = 8;
	float ky = 700 + keyboardSlide.value * 400;
	SetOpacity(1 - keyboardSlide.value);
	Shape(Box(kx, ky - 12, kw, 300, 0x80000000, 20).Soft(40));
	Shape(Box(kx, ky, kw, 300, Alpha(SURFACE, 0.97f), 20).Outline(2, LINE));
	float x0 = kx + 32, y0 = ky + 24;
	static const char* const bottom[3] = { "Space", "Delete", "Done" };
	static const int starts[3] = { 0, 4, 7 }, spans[3] = { 4, 3, 3 };
	// The key highlight slides
	float hx, hw;
	if (keyRow < 4) {
		hx = x0 + keyColumn * (cell + gap);
		hw = cell;
	} else {
		int part = keyColumn < 4 ? 0 : keyColumn < 7 ? 1 : 2;
		hx = x0 + starts[part] * (cell + gap);
		hw = spans[part] * cell + (spans[part] - 1) * gap;
	}
	keyX.To(hx, 26);
	keyY.To(keyRow * 52.0f, 26);
	for (int r = 0; r < 4; r++)
		for (int c = 0; c < 10; c++)
			Rect(x0 + c * (cell + gap), y0 + r * 52, cell, 44, SURFACE2, 8);
	for (int i = 0; i < 3; i++) {
		float x = x0 + starts[i] * (cell + gap), w = spans[i] * cell + (spans[i] - 1) * gap;
		Shape(Box(x, y0 + 4 * 52, w, 44, i == 2 ? ACCENT_BG : SURFACE2, 8).Outline(i == 2 ? 2.0f : 0.0f, ACCENT));
	}
	Rect(keyX.value, y0 + keyY.value, hw, 44, ACCENT, 8);
	for (int r = 0; r < 4; r++)
		for (int c = 0; c < 10; c++) {
			char label[2] = { (char)toupper((unsigned char)SEARCH_KEYS[r][c]), 0 };
			bool on = r == keyRow && c == keyColumn;
			TextMiddle(x0 + c * (cell + gap), y0 + r * 52 + 22, cell, LABEL_BOLD, label, on ? ON_ACCENT : TEXT);
		}
	for (int i = 0; i < 3; i++) {
		float x = x0 + starts[i] * (cell + gap), w = spans[i] * cell + (spans[i] - 1) * gap;
		bool on = keyRow == 4 && keyColumn >= starts[i] && keyColumn < starts[i] + spans[i];
		TextMiddle(x, y0 + 4 * 52 + 22, w, LABEL_BOLD, bottom[i], on ? ON_ACCENT : i == 2 ? ACCENT : TEXT);
	}
	SetOpacity(1);
}

// ---- Library and All games ----

const char* const EMPTY_LIBRARY_HINT = "Your library is empty: link Steam and your other stores at play.geforcenow.com";
const char* const EMPTY_LIBRARY_HELP =
	"Your GeForce NOW library is empty. Link Steam, Epic or Xbox at play.geforcenow.com, sync, then restart XenonNow.";

void DrawGrid(int i) {
	const std::vector<int>& found = Matches(i);
	const std::vector<Game>& list = *lists[i];
	int count = (int)found.size();
	int sel = selected[i];

	// Scrolls a row at a time, keeping the selected row second from the top once there's room
	int selRow = sel / COLUMNS, rows = (count + COLUMNS - 1) / COLUMNS;
	int topRow = selRow - 1 < 0 ? 0 : selRow - 1;
	if (topRow > rows - 3)
		topRow = rows - 3 < 0 ? 0 : rows - 3;
	gridScroll.To(topRow * GRID_ROW, 14);
	float scroll = gridScroll.value;
	int firstRow = (int)(scroll / GRID_ROW);
	if (count)
		FocusGlow(GRID_X + (sel % COLUMNS) * (TILE_W + TILE_GAP), GRID_Y + selRow * GRID_ROW - scroll,
			focus == FOCUS_CONTENT);
	// Two rows past the screen too: Tile fetches their pictures ahead
	for (int row = firstRow; row < firstRow + 7 && row < rows; row++)
		for (int column = 0; column < COLUMNS; column++) {
			int index = row * COLUMNS + column;
			if (index >= count)
				break;
			Tile(list[found[index]], GRID_X + column * (TILE_W + TILE_GAP), GRID_Y + row * GRID_ROW - scroll);
		}
	if (count && focus == FOCUS_CONTENT)
		Prefetch(&list[found[sel]]);
	if (count)
		FocusRing();
	else
		Text(96, GRID_Y + 20, LABEL, !query[i].empty() ? "No games match your search." : i == 0 ? EMPTY_LIBRARY_HELP : "No games here yet.", MUTED);
	// Tiles scroll away under the title line
	Rect(0, 0, 1920, 196, BG);
	Shape(Box(0, 196, 1920, 40, BG).Vertical(BG, Alpha(BG, 0)));

	char countText[48];
	_snprintf(countText, sizeof(countText), "%u game%s", (unsigned)list.size(), list.size() == 1 ? "" : "s");
	countText[sizeof(countText) - 1] = 0;
	float end = Text(96, 138, H2, i == 0 ? "My library" : "All games", TEXT);
	end = Text(end + 24, 146, BODY, countText, DIM);
	// An empty library usually means no stores are linked: games from All games then get refused
	if (lists[0] && lists[0]->empty())
		Text(end + 24, 146, BODY, Fit(BODY, EMPTY_LIBRARY_HINT, 1224 - 48 - end).c_str(), WARN);
	SearchField(i, 1224, 130, 600);
}

// ---- Home ----

// Home's genre rows: a title, the catalog's name for the genre as Game::genres has it (the catalog logs them all), and
// optionally a genre to leave out: racing games are sports too, and already have their own row
struct HomeGenre {
	const char* title;
	const char* name;
	const char* without;
};
const HomeGenre HOME_GENRES[HOME_ROWS - 2] = {
	{ "Free to Play", "FREETOPLAY " }, { "RTX ON", "RTXENABLED " }, { "Action", "ACTION " }, { "RPG", "ROLEPLAYING " },
	{ "Shooter", "FIRSTPERSONSHOOTER " }, { "Racing", "RACING " }, { "Sports", "SPORTS ", "RACING " },
	{ "Adventure", "ADVENTURE " }, { "Strategy", "STRATEGY " }, { "Simulation", "SIMULATION " },
};

// The most popular games are free to play, so they'd be in Popular, Free to Play and a genre row or two: Popular and
// Action leave them out
const char* const FREE_HITS[] = { "Fortnite", "Counter-Strike 2", "Genshin Impact", "Dota 2" };

bool FreeHit(const Game& game) {
	for (size_t i = 0; i < sizeof(FREE_HITS) / sizeof(FREE_HITS[0]); i++)
		if (game.title == FREE_HITS[i])
			return true;
	return false;
}

bool HasGenre(const Game& game, const char* name) {
	return (" " + game.genres).find(std::string(" ") + name) != std::string::npos;
}

bool InGenre(const Game& game, const HomeGenre& genre) {
	if (!HasGenre(game, genre.name) || (genre.without && HasGenre(game, genre.without)))
		return false;
	return genre.name != HOME_GENRES[2].name || !FreeHit(game);
}

// The games of a Home row: recently played, the most popular of all games, then the most popular of each genre
int HomeRow(int row, const Game** out) {
	int n = 0;
	if (row == 0 && lists[0]) {
		if (haveRunningGame)
			out[n++] = &runningGame;
		for (size_t g = 0; g < lists[0]->size() && n < HOME_MAX; g++)
			if (!(*lists[0])[g].lastPlayed.empty() && !IsRunning((*lists[0])[g]))
				out[n++] = &(*lists[0])[g];
	} else if (row == 1 && lists[1]) {
		for (size_t g = 0; g < lists[1]->size() && n < HOME_MAX; g++)
			if (!FreeHit((*lists[1])[g]))
				out[n++] = &(*lists[1])[g];
	} else if (row >= 2 && lists[1]) {
		for (size_t g = 0; g < lists[1]->size() && n < HOME_MAX; g++)
			if (InGenre((*lists[1])[g], HOME_GENRES[row - 2]))
				out[n++] = &(*lists[1])[g];
	}
	return n;
}

const char* HomeTitle(int row) {
	return row == 0 ? "Continue playing" : row == 1 ? "Popular on XenonNow" : HOME_GENRES[row - 2].title;
}

void DrawHome() {
	const float HOME_Y = 140, ROW_H = 56 + TILE_H + 50;
	// Scrolls a row at a time, keeping the selected row second from the top once there's room
	int shown = 0, selectedAt = 0;
	const Game* games[HOME_MAX];
	for (int row = 0; row < HOME_ROWS; row++)
		if (HomeRow(row, games)) {
			if (row == homeRow)
				selectedAt = shown;
			shown++;
		}
	int top = selectedAt - 1 < 0 ? 0 : selectedAt - 1;
	if (top > shown - 3)
		top = shown - 3 < 0 ? 0 : shown - 3;
	homeY.To(top * ROW_H, 14);
	// Where the selected tile is, for the glow behind the tiles
	float y = HOME_Y - homeY.value;
	for (int row = 0; row < HOME_ROWS; row++) {
		int n = HomeRow(row, games);
		if (!n)
			continue;
		if (row == homeRow) {
			int column = homeColumn[row] < n ? homeColumn[row] : n - 1;
			if (focus == FOCUS_CONTENT)
				Prefetch(games[column]);
			int first = column - 3 < 0 ? 0 : column - 3;
			homeScroll[row].To(first * (TILE_W + TILE_GAP), 14);
			FocusGlow(GRID_X + column * (TILE_W + TILE_GAP) - homeScroll[row].value, y + 56, focus == FOCUS_CONTENT);
		}
		y += ROW_H;
	}
	y = HOME_Y - homeY.value;
	for (int row = 0; row < HOME_ROWS; row++) {
		int n = HomeRow(row, games);
		if (!n) {
			homeScroll[row].Jump(0);
			continue;
		}
		// Rows well off the screen are skipped; Tile still fetches pictures for the ones just past it
		if (y > -2 * ROW_H && y < 1080 + ROW_H) {
			Text(96, y, H2, HomeTitle(row), TEXT);
			int column = homeColumn[row] < n ? homeColumn[row] : n - 1;
			// Scrolls so the selected tile is never last on screen
			int first = column - 3 < 0 ? 0 : column - 3;
			if (row != homeRow)
				homeScroll[row].To(first * (TILE_W + TILE_GAP), 14);
			for (int c = 0; c < n; c++)
				Tile(*games[c], GRID_X + c * (TILE_W + TILE_GAP) - homeScroll[row].value, y + 56);
		}
		y += ROW_H;
	}
	if (!shown)
		Text(96, 150, LABEL, "Your games show up here once your library loads.", MUTED);
	FocusRing();
	// Rows scroll away under the tabs
	Rect(0, 0, 1920, HOME_Y - 40, BG);
	Shape(Box(0, HOME_Y - 40, 1920, 40, BG).Vertical(BG, Alpha(BG, 0)));
}

// ---- A game's page ----

// Fills the screen with a wide picture; a square or tall one is shown whole on the right instead of zoomed in
void HeroPicture(D3DTexture* picture) {
	D3DSURFACE_DESC desc;
	if (SUCCEEDED(picture->GetLevelDesc(0, &desc)) && desc.Width < desc.Height * 1.4f) {
		float w = 1080 * desc.Width / (float)desc.Height;
		Image(picture, 1920 - w, 0, w, 1080, 0);
	} else {
		float u0, v0, u1, v1;
		Cover(picture, 1920, 1080, u0, v0, u1, v1);
		Image(picture, 0, 0, 1920, 1080, 0, u0, v0, u1, v1);
	}
}

// "Played 2 days ago" from an ISO 8601 date, by the console's clock; empty if there's no date
std::string PlayedAgo(const std::string& iso) {
	int year, month, day;
	if (iso.size() < 10 || sscanf(iso.c_str(), "%d-%d-%d", &year, &month, &day) != 3)
		return std::string();
	SYSTEMTIME now;
	GetSystemTime(&now);
	// Days from a fixed point, months as 30.6 days: close enough for days, weeks or months
	long then = year * 365L + (month * 306 + 5) / 10 + day;
	long today = now.wYear * 365L + (now.wMonth * 306 + 5) / 10 + now.wDay;
	long days = today - then;
	if (days < 0 || now.wYear < 2024)    // the console's clock isn't set
		return "Played before";
	if (days == 0)
		return "Played today";
	if (days == 1)
		return "Played yesterday";
	char text[48];
	if (days < 14)
		_snprintf(text, sizeof(text), "Played %ld days ago", days);
	else if (days < 60)
		_snprintf(text, sizeof(text), "Played %ld weeks ago", days / 7);
	else if (days < 730)
		_snprintf(text, sizeof(text), "Played %ld months ago", days / 30);
	else
		_snprintf(text, sizeof(text), "Played %ld years ago", days / 365);
	text[sizeof(text) - 1] = 0;
	return text;
}

// The store dropdown right of PLAY (by is the button's top), and its list below while it's open
void DrawStoreChoice(const Game& game, float by) {
	const float x = 336, w = 330, h = 64;
	Rect(x, by, w, h, SURFACE2, 8);
	Shape(Box(x, by, w, h, 0, 8).Outline(2, detailOnStore && !detailListOpen ? ACCENT : LINE));
	Text(x + 24, by + 9, CAPS, "STORE", MUTED, 2);
	std::string name = Fit(LABEL_BOLD, StoreName(game.stores[detailStore].store), w - 90);
	Text(x + 24, by + 27, LABEL_BOLD, name.c_str(), TEXT);
	float cx = x + w - 36, cy = by + h / 2;
	float d = detailListOpen ? -1.0f : 1.0f;    // the chevron points up while the list is open
	Line(cx - 7, cy - 3.5f * d, cx, cy + 3.5f * d, 3.5f, TEXT, TEXT);
	Line(cx, cy + 3.5f * d, cx + 7, cy - 3.5f * d, 3.5f, TEXT, TEXT);
	if (!detailListOpen)
		return;
	const float ly = by + h + 10, rowH = 68;
	float lh = 16 + rowH * game.stores.size();
	Shape(Box(x, ly + 18, w, lh, Alpha(0xFF000000, 0.55f), 12).Soft(40));
	Rect(x, ly, w, lh, SURFACE, 12);
	Shape(Box(x, ly, w, lh, 0, 12).Outline(2, LINE));
	for (size_t s = 0; s < game.stores.size(); s++) {
		float ry = ly + 8 + s * rowH;
		bool focused = s == detailListRow, current = s == detailStore;
		if (focused) {
			Rect(x + 8, ry, w - 16, rowH, ACCENT_BG, 8);
			Shape(Box(x + 8, ry, w - 16, rowH, 0, 8).Outline(2, ACCENT));
		}
		std::string label = Fit(LABEL_BOLD, StoreName(game.stores[s].store), w - 110);
		Text(x + 28, ry + 10, LABEL_BOLD, label.c_str(), focused || current ? TEXT : MUTED);
		std::string played = PlayedAgo(game.stores[s].lastPlayed);
		const char* note = !game.stores[s].owned ? "Not in your library" : played.empty() ? "In your library" :
			played.c_str();
		Text(x + 28, ry + 41, SMALL, note, focused ? ACCENT : MUTED);
		if (current) {
			float kx = x + w - 52, ky = ry + rowH / 2;
			Line(kx, ky, kx + 6, ky + 6, 3.5f, ACCENT, ACCENT);
			Line(kx + 6, ky + 6, kx + 18, ky - 7, 3.5f, ACCENT, ACCENT);
		}
	}
}

void DrawDetail() {
	const Game& game = detailGame;
	detailFade.To(1, 10);
	float fade = detailFade.value;
	Rect(0, 0, 1920, 1080, BG);
	SetOpacity(fade);
	// The full-width picture first; the tile's smaller one until it's here
	// The tile's picture, then the sharp one fading in over it when it arrives
	// Nothing but the background until the sharp picture is here, then it fades in
	D3DTexture* sharp = ImagesGet(CatalogImageUrl(game.hero, SHARP_PICTURE), SHARP_URGENCY);
	sharpFade.To(sharp ? 1.0f : 0.0f, 8);
	Shape(Box(1000, -300, 1100, 1100, Alpha(0xFF2E5A22, 0.45f), 550).Soft(420));
	if (sharp) {
		SetOpacity(fade * sharpFade.value);
		HeroPicture(sharp);
		SetOpacity(fade);
	}
	Shape(Box(0, 0, 1400, 1080, BG).Horizontal(Alpha(BG, 0.96f), Alpha(BG, 0)));
	Shape(Box(0, 480, 1920, 600, BG).Vertical(Alpha(BG, 0), BG));

	// Three lines of the description; pressing down slides the page up and shows all of it
	std::vector<std::string> lines = WrapLines(LABEL, game.description, 1100);
	size_t shown = detailExpanded ? lines.size() : (lines.size() < 3 ? lines.size() : 3);
	float base = 250 + (1 - fade) * 40;
	float bodyTop = base + 470;    // well below the PLAY button
	float fullBottom = bodyTop + lines.size() * 34.0f;
	detailScroll.To(detailExpanded && fullBottom > 980 ? fullBottom - 980 : 0, 12);
	float y = base - detailScroll.value;
	bool resumes = !runningAppId.empty() && game.appId == runningAppId;
	Text(96, y, CAPS, resumes ? "RUNNING IN THE CLOUD" : game.lastPlayed.empty() ? "READY TO PLAY" : "RECENTLY PLAYED",
		ACCENT, 3);
	Font big = TextWidth(HERO, game.title.c_str()) <= 1300 ? HERO : H1;
	Text(96, y + 30, big, Fit(big, game.title, 1300).c_str(), TEXT);
	bool choice = game.stores.size() > 1;
	std::string store = StoreName(game.store);
	if (choice) {
		// The stores it's in the library on (they come first), or that it isn't
		size_t owned = 0;
		while (owned < game.stores.size() && game.stores[owned].owned)
			owned++;
		store = owned ? "In your library on " : "Not in your library";
		for (size_t s = 0; s < owned; s++)
			store += (s ? (s + 1 == owned ? " and " : ", ") : "") + StoreName(game.stores[s].store);
		store = Fit(LABEL, store, 1300);
	}
	Text(100, y + 142, LABEL, store.empty() ? "Ready to play" : store.c_str(), MUTED);
	float by = y + 200;
	Shape(Box(92, by - 4, 228, 72, Alpha(ACCENT, 0.45f), 12).Soft(26));
	Rect(96, by, 220, 64, ACCENT, 8);
	TextMiddle(96, by + 32, 220, BUTTON, resumes ? "RESUME" : "PLAY", ON_ACCENT, 2);
	// GeForce NOW runs one game at a time
	if (!resumes && haveRunningGame && !detailListOpen) {
		std::string note = Fit(SMALL, "Playing this ends " + runningGame.title + ", which is still running in the cloud.",
			1100);
		Text(100, by + 86, SMALL, note.c_str(), MUTED);
	}
	float ty = bodyTop - detailScroll.value;
	for (size_t i = 0; i < shown; i++) {
		std::string line = lines[i];
		if (!detailExpanded && i == shown - 1 && lines.size() > shown)
			line = Fit(LABEL, line + " \xE2\x80\xA6", 1100);
		float ly = ty + i * 34;
		if (ly > -40 && ly < 1000)
			Text(96, ly, LABEL, line.c_str(), detailExpanded ? TEXT : MUTED);
	}
	Logo(96, 44 - detailScroll.value, false);
	// Over the description: the store list opens down across it
	if (choice)
		DrawStoreChoice(game, by);
	const char* play = resumes ? "Resume" : "Play";
	const char* const hints[] = { "A", play, "B", "Back" };
	const char* const more[] = { "A", play, "B", "Back", "\xE2\x86\x93", "More" };
	const char* const less[] = { "A", play, "B", "Back", "\xE2\x86\x91", "Less" };
	static const char* const storeHints[] = { "A", "Change store", "B", "Back", "\xE2\x86\x93", "More" };
	static const char* const listHints[] = { "A", "Choose", "B", "Close" };
	if (detailConfirmEnd)
		;    // the question below has its own
	else if (detailListOpen)
		HintBar(listHints, 2);
	else if (detailOnStore)
		HintBar(storeHints, lines.size() > 3 && !detailExpanded ? 3 : 2);
	else if (lines.size() > 3)
		HintBar(detailExpanded ? less : more, 3);
	else
		HintBar(hints, 2);
	SetOpacity(1);
	// PLAY on another game while one is left running: GeForce NOW runs one at a time
	endFade.To(detailConfirmEnd ? 1.0f : 0.0f, 16);
	if (endFade.value > 0.01f && haveRunningGame) {
		std::string title = "End " + Fit(TITLE, runningGame.title, 440) + "?";
		std::string body = "It's still running in the cloud. GeForce NOW plays one game at a time, so starting " +
			Fit(LABEL, game.title, 300) + " ends it. Progress it hasn't saved will be lost.";
		Dialog(title.c_str(), body.c_str(), "Cancel", "End and play", detailConfirmRow, endFade.value, true);
		static const char* const confirmHints[] = { "A", "Choose", "B", "Cancel" };
		SetOpacity(endFade.value);
		HintBar(confirmHints, 2);
		SetOpacity(1);
	}
}

// ---- Settings ----

// The chosen server region, if this login's provider still lists it; empty for Auto
std::string ServerChoice() {
	EnterCriticalSection(&stateLock);
	bool listed = !settings.server.empty() && settings.serverProvider == serversOf &&
		std::find(servers.begin(), servers.end(), settings.server) != servers.end();
	LeaveCriticalSection(&stateLock);
	return listed ? settings.server : std::string();
}

const char* RowName(SettingsRowId row) {
	static const char* const names[] = { "Resolution", "Frame rate", "Max bitrate", "Deblocking", "Decoder threads",
		"Record next game", "Decoder benchmark", "Screenshot button", "Sign out", "Update XenonNow", "Check for updates", "Detailed logging",
		"API proxy", "Sync library", "Connect account", "Server", "Stream proxy" };
	// One name per SettingsRowId, in its order
	static_assert(sizeof(names) / sizeof(names[0]) == ROW_STREAM_PROXY + 1, "a settings row has no name");
	return names[row];
}

std::string RowValue(SettingsRowId row) {
	char text[48] = "";
	switch (row) {
	case ROW_RESOLUTION:
		return settings.resolution == RES_1080 ? "1920 \xC3\x97 1080" : settings.resolution == RES_720 ? "1280 \xC3\x97 720"
			: "960 \xC3\x97 544";
	case ROW_FPS: _snprintf(text, sizeof(text), "%d fps", settings.fps); break;
	case ROW_BITRATE: _snprintf(text, sizeof(text), "%d Mbps", settings.maxKbps / 1000); break;
	case ROW_THREADS: _snprintf(text, sizeof(text), "%d", settings.decodeThreads); break;
	case ROW_DEBLOCKING:
		return settings.deblocking == DEBLOCK_AUTO ? "Auto" : settings.deblocking == DEBLOCK_ON ? "On" : "Off";
	case ROW_RECORD: return settings.record ? "On" : "Off";
	case ROW_SCREENSHOTS: return settings.screenshots ? "On" : "Off";
	case ROW_BENCHMARK: return "Run";
	case ROW_SIGN_OUT: return "Sign out";
	case ROW_UPDATE_CHECK: return settings.checkUpdates ? "On" : "Off";
	case ROW_LOGGING: return settings.detailedLog ? "On" : "Off";
	case ROW_PROXY: return settings.useProxy ? "On" : "Off";
	case ROW_SYNC: return "Sync";
	case ROW_CONNECT: return "Open";
	case ROW_SERVER: return ServerChoice().empty() ? "Auto" : ServerChoice();
	case ROW_STREAM_PROXY: return settings.streamProxy ? "On" : "Off";
	case ROW_UPDATE: {
		if (!settings.checkUpdates)
			return "Checks are off";
		std::string version = UpdateAvailable();
		if (!version.empty())
			return "v" + version + " available";
		UpdateState state = UpdateGetState();
		return state == UPDATE_CURRENT ? "Up to date" : state == UPDATE_FAILED ? "Couldn't check" : "Checking";
	}
	}
	text[sizeof(text) - 1] = 0;
	return text;
}

const char* RowNote(SettingsRowId row) {
	static const char* const threadNotes[6] = {
		"One thread decodes each picture: too slow for most games.",
		"Two threads share each picture, on the third core.",
		"Three threads share each picture, on the third core and half the second.",
		"Four threads share each picture, on the second and third cores. The first is left to drawing "
			"and sound.",
		"A fifth thread shares the first core with sound. Usually no faster than 4.",
		"All six hardware threads. Usually slower than 4: the first core also draws the screen.",
	};
	switch (row) {
	case ROW_RESOLUTION:
		return settings.resolution == RES_1080 ? "2.25 times the pixels of 1280 \xC3\x97 720. The console "
				"can't decode it in time yet: expect stutter and input lag."
			: settings.resolution == RES_720 ? "Sharper picture, but the console takes longer to decode each frame. Busy "
				"scenes can stutter."
			: "Smoother: 43% fewer pixels for the console to decode, scaled up by the GPU.";
	case ROW_FPS:
		return settings.fps == 60 ? "The console can't decode 60 frames a second fast enough yet."
			: "Steady on Xbox 360: the console decodes 30 frames a second in time.";
	case ROW_BITRATE:
		return "Higher looks sharper. Lower helps on Wi-Fi or a busy connection: a blurrier picture, but smoother.";
	case ROW_SERVER: {
		EnterCriticalSection(&stateLock);
		bool none = servers.empty();
		LeaveCriticalSection(&stateLock);
		if (!ServerChoice().empty())
			return "Games start on this server region. One far away adds lag, but can have a shorter queue. Your games "
				"and library stay the same.";
		if (none)
			return "GeForce NOW picks the server nearest you. Your login's provider lists no other regions to choose.";
		return "GeForce NOW picks the server nearest you. Choose a region to play on its servers instead.";
	}
	case ROW_DEBLOCKING:
		return settings.deblocking == DEBLOCK_AUTO ? "Smooths the edges between blocks, and skips it while "
				"the console falls behind, so busy scenes stutter less."
			: settings.deblocking == DEBLOCK_ON ? "Always smooths the edges between blocks. Busy scenes can stutter."
			: "Fastest decoding, but a blockier picture.";
	case ROW_THREADS: return threadNotes[settings.decodeThreads - 1];
	case ROW_RECORD: return "In a game, click both sticks to save 20 seconds of video for the decoder benchmark. Turns off once saved.";
	case ROW_SCREENSHOTS: return "Clicking both sticks saves a screenshot in the screenshots folder. Saving one stalls the "
		"picture for a few seconds.";
	case ROW_BENCHMARK: return "Times the decoder on the recorded clip. Takes about a minute.";
	case ROW_SIGN_OUT: return "Forget this console's GeForce NOW login. You'll sign in again with a code.";
	case ROW_UPDATE_CHECK:
		return "Looks for a new version on GitHub when XenonNow starts. Nothing installs unless you choose Update.";
	case ROW_LOGGING:
		return "Adds network and video details to XenonNow.log while you play. Turn it on when asked for help, play "
			"until the problem happens, then send XenonNow.log and XenonNow.previous.log.";
	case ROW_STREAM_PROXY: {
		Proxy proxy;
		std::string error;
		if (settings.proxy.empty())
			return "Add proxy=socks5://host:port to settings.txt in the XenonNow folder. Stream proxy needs SOCKS5 UDP relay.";
		if (!ProxyParse(settings.proxy, proxy, error) || proxy.type != PROXY_SOCKS5)
			return "Stream proxy needs a valid SOCKS5 address. HTTP proxies cannot carry the WebRTC UDP stream.";
		static std::string note;
		note = settings.streamProxy ? "On: WebRTC ICE, DTLS, video, audio and feedback packets use " + proxy.host +
			" through SOCKS5 UDP ASSOCIATE." : "Off: the stream connects directly. Turn on to route WebRTC UDP through " +
			proxy.host + ".";
		return note.c_str();
	}
	case ROW_PROXY: {
		// The address without a login in it, which may be someone's password
		static std::string note;
		Proxy proxy;
		std::string error;
		if (settings.proxy.empty())
			return "For countries GeForce NOW doesn't serve: game lists and starting games go through a proxy in a "
				"country it does. Add a line proxy=host:port to settings.txt in the XenonNow folder, then turn this on.";
		if (!ProxyParse(settings.proxy, proxy, error))
			note = "proxy= in settings.txt can't be used: " + error + ".";
		else if (!settings.useProxy)
			note = "Off: GeForce NOW is reached directly. Turn on to go through " + proxy.host + " for game lists and "
				"starting games.";
		else
			note = "Game lists and starting games go through " + std::string(proxy.type == PROXY_SOCKS5 ? "the SOCKS5 "
				"proxy " : "the proxy ") + proxy.host + ". Sign-in stays direct; stream routing is controlled separately under Stream.";
		return note.c_str();
	}
	case ROW_CONNECT: {
		static std::string note;
		EnterCriticalSection(&stateLock);
		note = connectNote;
		LeaveCriticalSection(&stateLock);
		if (note.empty())
			return "Link Steam, Epic Games, Ubisoft, Xbox, Battle.net, GOG or Gaijin to GeForce NOW by signing in on "
				"your phone, so their games show up and start.";
		return note.c_str();
	}
	case ROW_SYNC: {
		static std::string note;
		EnterCriticalSection(&stateLock);
		note = syncNote;
		LeaveCriticalSection(&stateLock);
		if (note.empty())
			return "Games you bought on Steam, Xbox, Ubisoft or another store you linked to GeForce NOW missing? Press A "
				"to have GeForce NOW read those stores again. Link stores at play.geforcenow.com, Settings, Connections.";
		return note.c_str();
	}
	case ROW_UPDATE:
		if (!settings.checkUpdates)
			return "Turn on Check for updates to look for new versions.";
		if (UpdateInstallable())
			return "Press A to download the new version from GitHub and restart. Your login and settings stay, and "
				"this version is kept as default.xex.old.";
		if (!UpdateAvailable().empty())
			return "This release can't be installed from here: scan the code on the left to download it.";
		if (UpdateGetState() == UPDATE_FAILED)
			return "GitHub didn't answer. XenonNow checks again the next time it starts.";
		return "You have the latest version, v" XENONNOW_VERSION ".";
	}
	return "";
}

const char* RowTip(SettingsRowId row) {
	if (row == ROW_RESOLUTION)
		return "Tip: 960 \xC3\x97 544 plays smoothest on Xbox 360";
	if (row == ROW_THREADS)
		return "Tip: 4 threads decode fastest";
	return nullptr;
}

const char* CategoryNote(int category) {
	static const char* const notes[3] = {
		"Picture size, frame rate and how much bandwidth the stream may use.",
		"How the Xbox 360 decodes the video: speed against picture quality.",
		"Your GeForce NOW login, linked stores, updates, logging and the API proxy.",
	};
	return notes[category];
}

void SettingsRow(SettingsRowId row, float y, bool on) {
	const float x = 456, w = 800;
	Rect(x, y, w, 64, SURFACE, 10);
	if (on)
		Shape(Box(x, y, w, 64, 0x00000000, 10).Outline(2, ACCENT));
	Text(x + 24, y + 17, LABEL, RowName(row), row == ROW_SIGN_OUT ? DANGER : TEXT);
	std::string value = RowValue(row);
	if (row == ROW_RECORD || row == ROW_SCREENSHOTS || row == ROW_UPDATE_CHECK || row == ROW_LOGGING ||
		row == ROW_PROXY || row == ROW_STREAM_PROXY) {
		Toggle(x + w - 88, y + 18, row == ROW_RECORD ? settings.record : row == ROW_SCREENSHOTS ? settings.screenshots :
			row == ROW_LOGGING ? settings.detailedLog : row == ROW_PROXY ? settings.useProxy :
			row == ROW_STREAM_PROXY ? settings.streamProxy : settings.checkUpdates);
	} else if (row == ROW_UPDATE) {
		bool ready = settings.checkUpdates && UpdateInstallable();
		TextRight(x + w - 24, y + 17, ready ? LABEL_BOLD : LABEL, value.c_str(), ready ? ACCENT : MUTED);
	} else if (row == ROW_BENCHMARK || row == ROW_SYNC || row == ROW_CONNECT) {
		Shape(Box(x + w - 124, y + 14, 100, 36, 0x00000000, 8).Outline(2, ACCENT));
		TextMiddle(x + w - 124, y + 32, 100, LABEL_BOLD, row == ROW_SYNC ? "Sync" : row == ROW_CONNECT ? "Open" : "Run",
			ACCENT);
	} else if (row == ROW_SIGN_OUT) {
		TextRight(x + w - 24, y + 17, LABEL, "Press A", on ? TEXT : MUTED);
	} else {
		std::string text = on ? "\xE2\x80\xB9   " + value + "   \xE2\x80\xBA" : value;
		TextRight(x + w - 24, y + 17, LABEL_BOLD, text.c_str(), on ? ACCENT : MUTED);
	}
}

void VersionInfo();

void DrawSettings() {
	bool inRows = focus == FOCUS_ROWS;
	Text(96, 140, H1, "Settings", TEXT);
	Text(98, 216, LABEL, inRows ? "Changes apply to the next game you start" : "Choose a category, then press A",
		MUTED);
	// Categories, the highlight sliding between them
	categoryY.To(320 + settingsCategory * 72.0f, 20);
	bool categoriesFocused = focus == FOCUS_CATEGORIES;
	Shape(Box(96, categoryY.value, 300, 56, SURFACE2, 10).Outline(categoriesFocused ? 2.0f : 0.0f, ACCENT));
	Rect(96, categoryY.value + 12, 4, 32, ACCENT, 2);
	for (int i = 0; i < 3; i++) {
		bool on = i == settingsCategory;
		Text(124, 320 + i * 72.0f + 13, on ? LABEL_BOLD : LABEL, CATEGORIES[i], on ? TEXT : MUTED);
	}

	// The category's rows; the developer ones in a box of their own. Dimmed until the category is open.
	SetOpacity(inRows ? 1.0f : 0.55f);
	float y = 320;
	static const char* const headers[3] = { "STREAM", "DECODER", "ACCOUNT" };
	Text(456, y, CAPS, headers[settingsCategory], DIM, 3);
	y += 34;
	bool developerStarted = false;
	for (int i = 0; i < SETTINGS_ROWS; i++) {
		SettingsRowId row = SETTINGS_ROW_IDS[i];
		if (CategoryOf(row) != settingsCategory)
			continue;
		if (DeveloperRow(row) && !developerStarted) {
			developerStarted = true;
			y += 12;
			int developerRows = 0;
			for (int j = 0; j < SETTINGS_ROWS; j++)
				developerRows += DeveloperRow(SETTINGS_ROW_IDS[j]) ? 1 : 0;
			Shape(Box(444, y, 824, developerRows * 76.0f + 62, 0x00000000, 14).Outline(2, Alpha(WARN, 0.7f)));
			Text(468, y + 14, CAPS, "DEVELOPER", WARN, 3);
			Rect(610, y + 10, 196, 26, 0xFF3A2A10, 13);
			TextMiddle(610, y + 23, 196, CHIP, "Debug builds only", WARN);
			y += 52;
		}
		SettingsRow(row, y, inRows && i == settingsRow);
		y += 76;
	}
	SetOpacity(1);

	// What the selected row, or the category, is about
	const float px = 1300, pw = 524;
	Shape(Box(px, 320, pw, 600, SURFACE, 16).Outline(2, LINE));
	if (inRows) {
		SettingsRowId current = SETTINGS_ROW_IDS[settingsRow];
		std::string eyebrow = RowName(current);
		for (size_t i = 0; i < eyebrow.size(); i++)
			eyebrow[i] = (char)toupper((unsigned char)eyebrow[i]);
		Text(px + 36, 356, CAPS, eyebrow.c_str(), ACCENT, 3);
		Text(px + 36, 386, TITLE, RowValue(current).c_str(), current == ROW_SIGN_OUT ? DANGER : TEXT);
		float noteY = 460;
		// A red badge: 1080p and 60 fps play, but the console can't keep up with them yet. A green one on the choices
		// that suit the console best.
		bool experimental = (current == ROW_RESOLUTION && settings.resolution == RES_1080) ||
			(current == ROW_FPS && settings.fps == 60);
		bool recommended = (current == ROW_FPS && settings.fps == 30) ||
			(current == ROW_THREADS && settings.decodeThreads == 4) ||
			(current == ROW_DEBLOCKING && settings.deblocking == DEBLOCK_AUTO);
		if (experimental || recommended) {
			const char* label = experimental ? "EXPERIMENTAL" : "RECOMMENDED";
			DWORD color = experimental ? DANGER : ACCENT;
			float bw = TextWidth(CAPS, label) + 12 * 2 + 36;
			Rect(px + 36, 456, bw, 36, experimental ? DANGER_BG : ACCENT_BG, 18);
			Shape(Box(px + 36, 456, bw, 36, 0, 18).Outline(2, color));
			Text(px + 54, 465, CAPS, label, color, 2);
			noteY = 512;
		}
		TextWrapped(px + 36, noteY, pw - 72, LABEL, RowNote(current), MUTED, 32);
		const char* tip = RowTip(current);
		if (tip) {
			Rect(px + 36, 840, pw - 72, 52, ACCENT_BG, 10);
			Text(px + 56, 852, BODY, tip, ACCENT);
		}
	} else {
		Text(px + 36, 356, CAPS, "CATEGORY", ACCENT, 3);
		Text(px + 36, 386, TITLE, CATEGORIES[settingsCategory], TEXT);
		TextWrapped(px + 36, 460, pw - 72, LABEL, CategoryNote(settingsCategory), MUTED, 32);
	}
	VersionInfo();
}

void QrTile(const char* url, float x, float y, float side);

// Under the categories: this build's version, and where to get a newer one
void VersionInfo() {
	Text(98, 568, SMALL, "XenonNow v" XENONNOW_VERSION, DIM);
	std::string update = settings.checkUpdates ? UpdateAvailable() : std::string();
	if (update.empty())
		return;
	std::string title = "v" + update + " is out";
	Text(98, 612, LABEL_BOLD, title.c_str(), ACCENT);
	TextWrapped(98, 656, 300, SMALL, UpdateInstallable() ? "Install it from Account, or scan to download it yourself."
		: "Scan to download it on your phone or PC, then copy it over this version.", MUTED, 28);
	QrTile("https://" XENONNOW_RELEASES "/latest", 98, 752, 168);
}

// Connect account: the stores, each linked or not, picked with up and down
void ConnectWindow(float fade) {
	std::vector<std::string> linked;
	EnterCriticalSection(&stateLock);
	linked = linkedStores;
	LeaveCriticalSection(&stateLock);
	SetOpacity(fade);
	Rect(0, 0, 1920, 1080, 0xA6000000);
	const float w = 760, rowH = 72, h = 236 + CONNECT_COUNT * (rowH + 8), x = (1920 - w) / 2,
		y = (1080 - h) / 2 + (1 - fade) * 30;
	Shape(Box(x, y + 20, w, h, 0x8C000000, 20).Soft(60));
	Shape(Box(x, y, w, h, SURFACE, 20).Outline(2, LINE));
	Mark(x + 48, y + 48, 56);
	Text(x + 124, y + 52, TITLE, "Connect an account", TEXT);
	TextWrapped(x + 124, y + 108, w - 172, LABEL, "You'll sign in to the store on your phone. Its games then show up "
		"in your library.", MUTED, 30);
	for (int i = 0; i < CONNECT_COUNT; i++) {
		float ry = y + 200 + i * (rowH + 8);
		bool on = i == connectRow;
		bool isLinked = false;
		for (size_t s = 0; s < linked.size() && !isLinked; s++)
			isLinked = linked[s] == CONNECT_STORES[i];
		Shape(Box(x + 48, ry, w - 96, rowH, SURFACE2, 10).Outline(on ? 3.0f : 0.0f, ACCENT));
		Text(x + 76, ry + 21, LABEL_BOLD, StoreName(CONNECT_STORES[i]).c_str(), TEXT);
		TextRight(x + w - 76, ry + 21, LABEL, isLinked ? "Connected" : "Not connected", isLinked ? ACCENT : MUTED);
	}
	SetOpacity(1);
}

// The store's sign-in page as a QR code while the worker waits for GeForce NOW to list the link
void DrawLink(const std::string& store, const std::string& url, const std::string& line) {
	Background(560, -420);
	const float cx = 260, cw = 1400, cy = 200, ch = 640;
	Shape(Box(cx, cy, cw, ch, SURFACE, 20).Outline(2, LINE));
	const float side = 560;
	QrTile(url.c_str(), cx + cw - 60 - side, cy + 60, side);
	float tw = cw - 60 - side - 60 - 64;
	std::string title = "Connect " + store;
	Text(cx + 64, cy + 60, TITLE, title.c_str(), TEXT);
	std::string steps[3] = { "1   Scan the code with your phone",
		"2   Sign in to " + store + " and allow GeForce NOW", "3   Your phone then shows a page that can't load: that's fine, this screen moves on by itself" };
	for (int i = 0; i < 3; i++)
		TextWrapped(cx + 64, cy + 150 + i * 90, tw, LABEL, steps[i].c_str(), TEXT, 30);
	TextWrapped(cx + 64, cy + 450, tw, LABEL, line.c_str(), MUTED, 30);
	static const char* const hints[] = { "B", "Cancel" };
	HintBar(hints, 1);
}

// ---- The browsing screen ----

void DrawBrowse() {
	Background(tab == TAB_SETTINGS ? -300.0f : 1100.0f, -500);
	contentFade.To(1, 12);
	SetOpacity(contentFade.value);
	if (tab == TAB_HOME)
		DrawHome();
	else if (tab == TAB_SETTINGS)
		DrawSettings();
	else if (lists[tab == TAB_LIBRARY ? 0 : 1])
		DrawGrid(tab == TAB_LIBRARY ? 0 : 1);
	SetOpacity(1);
	TopBar();
	if (tab == TAB_LIBRARY || tab == TAB_ALL)
		SearchKeyboard();

	switch (focus) {
	case FOCUS_TABS: {
		static const char* const hints[] = { "A", "Open", "LB", "Tabs", "Y", "Search", "BACK", "Quit" };
		HintBar(hints, 4);
		break;
	}
	case FOCUS_SEARCH: {
		static const char* const hints[] = { "A", "Type", "B", "Clear", "LB", "Tabs", "BACK", "Quit" };
		HintBar(hints, 4);
		break;
	}
	case FOCUS_KEYBOARD: {
		static const char* const hints[] = { "A", "Type", "X", "Delete", "Y", "Space", "B", "Done" };
		HintBar(hints, 4);
		break;
	}
	case FOCUS_CATEGORIES: {
		static const char* const hints[] = { "A", "Open", "B", "Back" };
		HintBar(hints, 2);
		break;
	}
	case FOCUS_ROWS: {
		static const char* const hints[] = { "A", "Change", "B", "Back & save" };
		HintBar(hints, 2);
		break;
	}
	case FOCUS_UPDATE: {
		static const char* const hints[] = { "A", "Choose", "B", "Not now" };
		HintBar(hints, 2);
		break;
	}
	case FOCUS_CONNECT: {
		static const char* const hints[] = { "A", "Connect", "B", "Close" };
		HintBar(hints, 2);
		break;
	}
	default: {
		char position[32] = "";
		if (tab == TAB_LIBRARY || tab == TAB_ALL) {
			int i = tab == TAB_LIBRARY ? 0 : 1;
			int count = lists[i] ? (int)Matches(i).size() : 0;
			_snprintf(position, sizeof(position), "%d / %d", count ? selected[i] + 1 : 0, count);
			position[sizeof(position) - 1] = 0;
		}
		static const char* const hints[] = { "A", "Open", "Y", "Search", "LB", "Tabs", "LT", "Page", "BACK", "Quit" };
		HintBar(hints, tab == TAB_HOME ? 3 : 5, position);
		break;
	}
	}
	updateFade.To(focus == FOCUS_UPDATE ? 1.0f : 0.0f, 16);
	if (updateFade.value > 0.01f) {
		std::string title = "Update to v" + UpdateAvailable() + "?";
		Dialog(title.c_str(), "XenonNow downloads it from GitHub and restarts. Your login and settings stay.",
			"Not now", "Update", updateRow, updateFade.value, false, true);
	}
	static Anim connectFade;
	connectFade.To(focus == FOCUS_CONNECT ? 1.0f : 0.0f, 16);
	if (connectFade.value > 0.01f)
		ConnectWindow(connectFade.value);
	quitFade.To(focus == FOCUS_QUIT ? 1.0f : 0.0f, 16);
	if (quitFade.value > 0.01f)
		Dialog("Quit XenonNow?", "You'll go back to the Xbox dashboard. You stay signed in for next time.", "Stay",
			"Quit", quitRow, quitFade.value, false);
}

// ---- Sign-in and status ----

// The sign-in link as a QR code on a white tile, made once per link
void QrTile(const char* url, float x, float y, float side) {
	static std::string encoded;
	static std::vector<bool> dark;
	static int size;
	if (encoded != url) {
		encoded = url;
		if (!QrEncode(url, dark, size))
			size = 0;
	}
	if (!size)
		return;
	Rect(x, y, side, side, 0xFFF2F4F2, 16);
	// A quiet zone of three modules around the code
	float module = floorf(side / (size + 6));
	float left = x + (side - module * size) / 2, top = y + (side - module * size) / 2;
	for (int row = 0; row < size; row++)
		for (int column = 0; column < size; column++)
			if (dark[row * size + column])
				Rect(left + column * module - 0.5f, top + row * module - 0.5f, module + 1, module + 1, 0xFF0E0F10);
}

void DrawSignIn(const char* url, const char* userCode, const char* line, const std::vector<std::string>& logins,
	int choice, int recommended) {
	Background(560, -420);
	Shape(Box(1300, 700, 700, 700, Alpha(0xFF1F8A6A, 0.2f), 350).Soft(300));
	Logo((1920 - LogoWidth(true)) / 2, 150, true);
	const float cx = 300, cw = 1320, cy = 320;
	Shape(Box(cx, cy, cw, 560, SURFACE, 20).Outline(2, LINE));
	QrTile(url, cx + cw - 64 - 320, cy + 110, 320);
	TextCentered(cx + cw - 64 - 320, cy + 450, 320, BODY, "Or scan with your phone", MUTED);
	Text(cx + 64, cy + 60, TITLE, "Sign in on your phone or PC", TEXT);
	float end = Text(cx + 64, cy + 140, LABEL, "1   Go to", MUTED);
	// The link without https:// and without the code (step 2 shows it), cut to stay clear of the QR code
	std::string link = strncmp(url, "https://", 8) ? url : url + 8;
	if (link.find('?') != std::string::npos)
		link.erase(link.find('?'));
	Text(end + 16, cy + 140, LABEL_BOLD, Fit(LABEL_BOLD, link, cx + cw - 64 - 320 - 40 - (end + 16)).c_str(), TEXT);
	Text(cx + 64, cy + 196, LABEL, "2   Enter this code", MUTED);
	float x = cx + 64;
	for (const char* p = userCode; *p; p++) {
		if (*p == '-' || *p == ' ') {
			Rect(x + 22, cy + 300, 24, 6, DIM, 3);
			x += 78;
			continue;
		}
		char ch[2] = { *p, 0 };
		Shape(Box(x, cy + 250, 66, 96, SURFACE2, 10).Outline(2, LINE));
		TextMiddle(x, cy + 298, 66, CODE, ch, ACCENT);
		x += 78;
	}
	std::string account = logins.empty() || choice < 0 || choice >= (int)logins.size() ? "NVIDIA" : logins[choice];
	if (account.find(" (") != std::string::npos)
		account.erase(account.find(" ("));
	std::string step = "3   Sign in with your " + account + " account";
	Text(cx + 64, cy + 386, LABEL, Fit(LABEL, step, cx + cw - 64 - 320 - 40 - (cx + 64)).c_str(), MUTED);
	(void)recommended;
	Spinner(cx + 80, cy + 476, 14);
	Text(cx + 112, cy + 465, BODY, line, MUTED);
	if (logins.size() > 1) {
		static const char* const hints[] = { "B", "Change login", "BACK", "Quit" };
		HintBar(hints, 2);
	} else {
		static const char* const hints[] = { "BACK", "Quit" };
		HintBar(hints, 1);
	}
}

// Before the code: which login to sign in with. NVIDIA, or a GeForce NOW partner where one runs the service in the
// player's country (ABYA in Brazil...), each with its own accounts.
void DrawProviderPicker(const std::vector<std::string>& logins, int choice, int recommended) {
	Background(560, -420);
	Shape(Box(1300, 700, 700, 700, Alpha(0xFF1F8A6A, 0.2f), 350).Soft(300));
	Logo((1920 - LogoWidth(true)) / 2, 120, true);
	const float pw = 900, px = (1920 - pw) / 2;
	TextCentered(0, 270, 1920, TITLE, "How do you sign in to GeForce NOW?", TEXT);
	TextCentered(0, 330, 1920, LABEL, "Most people use NVIDIA. Pick a partner only if your account is with them.",
		MUTED);
	// Up to seven rows, scrolled to keep the choice in view
	const int visible = 7;
	const float rowH = 72, gap = 10, top = 400;
	int count = (int)logins.size();
	int first = choice - visible / 2;
	if (first > count - visible)
		first = count - visible;
	if (first < 0)
		first = 0;
	for (int i = first; i < count && i < first + visible; i++) {
		float y = top + (i - first) * (rowH + gap);
		bool on = i == choice;
		Shape(Box(px, y, pw, rowH, on ? SURFACE2 : SURFACE, 12).Outline(on ? 3.0f : 2.0f, on ? ACCENT : LINE));
		const char* tag = i == recommended && i != 0 ? "Suggested for your country" : nullptr;
		float tagW = tag ? TextWidth(SMALL, tag) + 24 : 0;
		Text(px + 32, y + 21, LABEL_BOLD, Fit(LABEL_BOLD, logins[i], pw - 64 - tagW).c_str(), TEXT);
		if (tag)
			TextRight(px + pw - 32, y + 25, SMALL, tag, ACCENT);
	}
	static const char* const hints[] = { "A", "Sign in", "BACK", "Quit" };
	HintBar(hints, 2);
}

void DrawStatus(const char* status) {
	Background(560, -420);
	Logo((1920 - LogoWidth(true)) / 2, 300, true);
	// The first line big, anything after a newline (such as why GeForce NOW refused) smaller below it
	std::string first = status, detail;
	size_t newline = first.find('\n');
	if (newline != std::string::npos) {
		detail = first.substr(newline + 1);
		first.erase(newline);
	}
	const char* line = first.c_str();
	if (!detail.empty())
		TextCentered(0, 532, 1920, BODY, Fit(BODY, detail, 1600).c_str(), MUTED);
	std::string text = Fit(H2, line, 1500);
	float w = TextWidth(H2, text.c_str());
	bool waiting = !g_relaunch && !strstr(line, "Press");
	if (waiting) {
		Spinner((1920 - w) / 2 - 10, 486, 14);
		Text((1920 - w) / 2 + 22, 468, H2, text.c_str(), TEXT);
	} else {
		Text((1920 - w) / 2, 468, H2, text.c_str(), TEXT);
	}
#if GFN_DEVELOPER_OPTIONS
	// The log, for debugging
	char lines[LOG_LINES][LOG_LINE_LENGTH];
	int count = LogCopyLines(lines, 14 < LOG_LINES ? 14 : LOG_LINES);
	for (int i = 0; i < count; i++)
		Text(96, 600 + i * 26.0f, SMALL, Fit(SMALL, lines[i], 1728).c_str(), DIM);
#endif
	if (g_relaunch && strstr(line, "Press A")) {
		static const char* const hints[] = { "A", "Game list", "BACK", "Quit" };
		HintBar(hints, 2);
	} else {
		static const char* const hints[] = { "BACK", "Quit" };
		HintBar(hints, 1);
	}
}

// ---- Over the stream ----

// Cursor mode's controls show for a few seconds after it's turned on
bool CursorHint(const OverlayView& view) {
	return view.cursor && !view.keyboard && !view.menu && Ms() - view.cursorOnAt < 5000;
}

DWORD videoSince;    // when this stream's first picture was shown, for the start tip
const DWORD TIP_MS = 8000;
Anim menuSlide, menuRowY, exitFade, overlayKeyX, overlayKeyY;

bool StartTip(const OverlayView& view) {
	return videoSince && Ms() - videoSince < TIP_MS && !view.menu && !view.keyboard && !view.confirmExit;
}

void DrawMenu(const OverlayView& view) {
	menuSlide.To(view.menu ? 0.0f : 1.0f, 18);
	if (menuSlide.value > 0.99f)
		return;
	float slide = menuSlide.value;
	SetOpacity(1 - slide);
	Rect(0, 0, 1920, 1080, 0x8C000000);
	float dx = -slide * 560;
	Rect(dx, 0, 560, 1080, Alpha(SURFACE, 0.96f));
	Mark(dx + 72, 72, 44);
	char title[128];
	EnterCriticalSection(&stateLock);
	strcpy(title, playingTitle);
	DWORD since = playingSince;
	LeaveCriticalSection(&stateLock);
	Text(dx + 72, 150, TITLE, Fit(TITLE, title[0] ? title : "In game", 440).c_str(), TEXT);
	char playing[64];
	_snprintf(playing, sizeof(playing), "Playing for %u min", since ? (Ms() - since) / 60000 : 0);
	playing[sizeof(playing) - 1] = 0;
	Text(dx + 74, 206, BODY, playing, MUTED);
	static const char* const notes[MENU_ROWS] = { "Close this menu", "Left stick moves, A/B/X click",
		"Type with the on-screen keyboard", "Resume later, here or on another device",
		"End the session and return to your games" };
	menuRowY.To(290 + view.menuRow * 110.0f, 22);
	Shape(Box(dx + 48, menuRowY.value, 464, 92, SURFACE2, 12).Outline(2, ACCENT));
	for (int row = 0; row < MENU_ROWS; row++) {
		float y = 290 + row * 110.0f;
		bool on = row == view.menuRow;
		Text(dx + 80, y + 18, LABEL_BOLD, OverlayMenuLabel(row, view), row == 4 ? DANGER : TEXT);
		Text(dx + 80, y + 54, SMALL, notes[row], on && row != 4 ? ACCENT : MUTED);
		if (row == 1)
			Toggle(dx + 432, y + 32, view.cursor);
	}
	Text(dx + 72, 950, SMALL, "Hold BACK + START for 3 seconds to force quit", DIM);
	float x = Hint(dx + 96, 1010, "A", "Select") + 40;
	Hint(x, 1010, "B", "Back to game");
	SetOpacity(1);
}

void DrawExitConfirm(const OverlayView& view) {
	exitFade.To(view.confirmExit ? 1.0f : 0.0f, 16);
	if (exitFade.value < 0.01f)
		return;
	char title[160], name[128];
	EnterCriticalSection(&stateLock);
	strcpy(name, playingTitle);
	LeaveCriticalSection(&stateLock);
	_snprintf(title, sizeof(title), "Exit %s?", name[0] ? Fit(TITLE, name, 420).c_str() : "the game");
	title[sizeof(title) - 1] = 0;
	Dialog(title, "This ends your session on the cloud PC. Progress the game hasn't saved will be lost.",
		"Keep playing", "Exit game", view.confirmRow, exitFade.value, true);
	SetOpacity(exitFade.value);
	float x = Hint(96, 1010, "A", "Select") + 40;
	Hint(x, 1010, "B", "Keep playing");
	SetOpacity(1);
}

// A backspace key's icon: an arrow-shaped outline with an x in it
void BackspaceIcon(float cx, float cy, DWORD color) {
	Line(cx - 22, cy, cx - 10, cy - 13, 2.5f, color, color);
	Line(cx - 22, cy, cx - 10, cy + 13, 2.5f, color, color);
	Line(cx - 10, cy - 13, cx + 22, cy - 13, 2.5f, color, color);
	Line(cx - 10, cy + 13, cx + 22, cy + 13, 2.5f, color, color);
	Line(cx + 22, cy - 13, cx + 22, cy + 13, 2.5f, color, color);
	Line(cx, cy - 6, cx + 12, cy + 6, 2.5f, color, color);
	Line(cx + 12, cy - 6, cx, cy + 6, 2.5f, color, color);
}

bool HeldKey(const char* label, const OverlayView& view) {
	return (!strcmp(label, "Shift") && view.shift) || (!strcmp(label, "Ctrl") && view.ctrl) ||
		(!strcmp(label, "Alt") && view.alt);
}

void DrawKeyboard(const OverlayView& view) {
	const float cell = 116, rowHeight = 64, gap = 8, split = 20;
	const float width = KEYBOARD_COLUMNS * cell, left = (1920 - width) / 2;
	const float top = 1080 - 72 - KEYBOARD_ROWS * rowHeight - split - 64;
	Shape(Box(left - 28, top - 18, width + 56, KEYBOARD_ROWS * rowHeight + split + 100, 0x80000000, 22).Soft(50));
	Shape(Box(left - 28, top - 28, width + 56, KEYBOARD_ROWS * rowHeight + split + 100, Alpha(SURFACE, 0.96f), 22)
		.Outline(2, LINE));
	overlayKeyX.To(left + view.keyColumn * cell + gap / 2, 26);
	overlayKeyY.To(top + view.keyRow * rowHeight + (view.keyRow >= KEYBOARD_SPECIAL_ROW ? split : 0), 26);
	for (int row = 0; row < KEYBOARD_ROWS; row++)
		for (int column = 0; column < KEYBOARD_COLUMNS; column++) {
			const char* label = OverlayKeyLabel(row, column, view.shift);
			bool special = row >= KEYBOARD_SPECIAL_ROW || strlen(label) > 1;
			bool held = HeldKey(label, view);
			float x = left + column * cell + gap / 2, y = top + row * rowHeight + (row >= KEYBOARD_SPECIAL_ROW ? split : 0);
			Shape(Box(x, y, cell - gap, rowHeight - gap, held ? ACCENT_BG : special ? 0xFF1A1D20 : SURFACE2, 10)
				.Outline(held ? 2.0f : 0.0f, ACCENT));
		}
	Rect(overlayKeyX.value, overlayKeyY.value, cell - gap, rowHeight - gap, ACCENT, 10);
	for (int row = 0; row < KEYBOARD_ROWS; row++)
		for (int column = 0; column < KEYBOARD_COLUMNS; column++) {
			const char* label = OverlayKeyLabel(row, column, view.shift);
			bool on = row == view.keyRow && column == view.keyColumn;
			bool special = row >= KEYBOARD_SPECIAL_ROW || strlen(label) > 1;
			bool held = HeldKey(label, view);
			float x = left + column * cell + gap / 2, y = top + row * rowHeight + (row >= KEYBOARD_SPECIAL_ROW ? split : 0);
			DWORD color = on ? ON_ACCENT : held ? ACCENT : special ? MUTED : TEXT;
			float middle = y + (rowHeight - gap) / 2;
			bool arrow = (unsigned char)label[0] >= 0x80;
			if (!strcmp(label, "Backspace"))
				BackspaceIcon(x + (cell - gap) / 2, middle, color);
			else
				TextMiddle(x, middle, cell - gap, arrow || !special ? LABEL_BOLD : BODY, label, color);
		}
	float lx = left, ly = top + KEYBOARD_ROWS * rowHeight + split + 6;
	static const char* const legend[] = { "A", "Type", "X", "Backspace", "Y", "Space", "LB", "Shift", "RB", "Enter",
		"B", "Close" };
	for (int i = 0; i < 12; i += 2)
		lx = Hint(lx, ly, legend[i], legend[i + 1]) + 36;
}

void DrawCursorHint() {
	const char* hint = "Cursor   A: click   B: right click   X: middle   Y: keyboard   BACK + START: menu";
	float w = TextWidth(BODY, hint) + 48;
	Rect((1920 - w) / 2, 984, w, 48, Alpha(SURFACE, 0.9f), 24);
	Text((1920 - w) / 2 + 24, 996, BODY, hint, TEXT);
}

// The start tip: how to open the menu, closing on its own
#if GFN_DEVELOPER_OPTIONS
// Developer option: both sticks clicked together save the next frame as a PNG in game:\screenshots on the USB drive
volatile bool screenshotWanted;
DWORD screenshotAt;
char screenshotName[64];

void SaveScreenshot() {
	CreateDirectoryA("game:\\screenshots", NULL);
	char path[96];
	for (int i = 1; i < 10000; i++) {
		sprintf(path, "game:\\screenshots\\XenonNow-%04d.png", i);
		if (GetFileAttributesA(path) == (DWORD)-1)    // no such file yet
			break;
	}
	device->BlockUntilIdle();
	D3DTexture* front = nullptr;
	DWORD start = Ms();
	HRESULT hr = device->GetFrontBuffer(&front);
	if (SUCCEEDED(hr)) {
		// The front buffer is tiled and little-endian, which D3DX saves with its bytes swapped (red and green
		// exchanged, blue lost), so it is copied into a plain linear texture first
		D3DSURFACE_DESC desc;
		front->GetLevelDesc(0, &desc);
		D3DTexture* copy = nullptr;
		hr = device->CreateTexture(desc.Width, desc.Height, 1, 0, D3DFMT_LIN_X8R8G8B8, 0, &copy, nullptr);
		D3DLOCKED_RECT src, dst;
		if (SUCCEEDED(hr) && SUCCEEDED(hr = front->LockRect(0, &src, nullptr, D3DLOCK_READONLY))) {
			copy->LockRect(0, &dst, nullptr, 0);
			bool tiled = XGIsTiledFormat(desc.Format) != 0;
			UINT width = (desc.Width + 31) & ~31;
			const DWORD* from = (const DWORD*)src.pBits;
			for (UINT y = 0; y < desc.Height; y++) {
				DWORD* row = (DWORD*)((BYTE*)dst.pBits + y * dst.Pitch);
				for (UINT x = 0; x < desc.Width; x++) {
					UINT at = tiled ? XGAddress2DTiledOffset(x, y, width, 4) : y * (src.Pitch / 4) + x;
					row[x] = _byteswap_ulong(from[at]) | 0xFF000000;
				}
			}
			copy->UnlockRect(0);
			front->UnlockRect(0);
			hr = D3DXSaveTextureToFileA(path, D3DXIFF_PNG, copy, NULL);
		}
		Log("Screenshot front buffer format 0x%08X%s", (unsigned)desc.Format, XGIsTiledFormat(desc.Format) ? " tiled" : "");
		if (copy)
			copy->Release();
		front->Release();
	}
	Log("Screenshot %s: 0x%08X in %u ms", path, (unsigned)hr, (unsigned)(Ms() - start));
	strcpy(screenshotName, SUCCEEDED(hr) ? strrchr(path, '\\') + 1 : "");
	screenshotAt = Ms();
}

void DrawScreenshotToast() {
	DWORD shown = Ms() - screenshotAt;
	if (!screenshotAt || shown > 2000)
		return;
	float fade = shown > 1600 ? (2000 - shown) / 400.0f : 1;
	SetOpacity(fade);
	const char* text = screenshotName[0] ? screenshotName : "Screenshot failed";
	float w = TextWidth(BODY, text) + 160, x = (1920 - w) / 2, y = 48;
	Shape(Box(x, y, w, 56, Alpha(SURFACE, 0.94f), 28).Outline(2, screenshotName[0] ? ACCENT : LINE));
	TextMiddle(x + 28, y + 28, 90, LABEL, screenshotName[0] ? "SAVED" : "", ACCENT);
	TextMiddle(x + 118, y + 28, w - 146, BODY, text, TEXT);
	SetOpacity(1);
}
#endif

void DrawStartTip() {
	DWORD shown = Ms() - videoSince;
	float fade = shown < 300 ? shown / 300.0f : shown > TIP_MS - 400 ? (TIP_MS - shown) / 400.0f : 1;
	SetOpacity(fade);
	const float w = 600, h = 150, x = (1920 - w) / 2, y = 1080 - 96 - h + (1 - fade) * 30;
	Shape(Box(x, y + 16, w, h, 0x80000000, 20).Soft(48));
	Shape(Box(x, y, w, h, Alpha(SURFACE, 0.94f), 20).Outline(2, LINE));
	Mark(x + 32, y + 32, 40);
	Text(x + 92, y + 30, H2, "Open the menu anytime", TEXT);
	Text(x + 92, y + 70, BODY, "Mouse cursor, keyboard or exit game", MUTED);
	float kx = x + 92, ky = y + 102;
	Shape(Box(kx, ky, 92, 34, SURFACE2, 17).Outline(2, ACCENT));
	TextMiddle(kx, ky + 17, 92, KEY, "BACK", TEXT, 1);
	TextMiddle(kx + 92, ky + 17, 36, LABEL, "+", MUTED);
	Shape(Box(kx + 128, ky, 92, 34, SURFACE2, 17).Outline(2, ACCENT));
	TextMiddle(kx + 128, ky + 17, 92, KEY, "START", TEXT, 1);
	Text(kx + 236, ky + 6, BODY, "press together", MUTED);
	float left = 1 - (float)shown / TIP_MS;
	Rect(x + 20, y + h - 6, w - 40, 3, LINE, 2);
	Rect(x + 20, y + h - 6, (w - 40) * (left > 0 ? left : 0), 3, ACCENT, 2);
	SetOpacity(1);
}

// ---- Menu input ----

void FinishMenu(MenuAction action) {
	menuResult.action = action;
	if (action == MENU_PLAY) {
		menuResult.appId = detailGame.appId;
		menuResult.title = detailGame.title;
		menuResult.resume = !runningAppId.empty() && detailGame.appId == runningAppId;
	}
	menuActive = false;
	SetEvent(menuDone);
}

void OpenDetail(const Game& game) {
	// The running game's page opens on the store it runs from, from any row
	detailGame = haveRunningGame && IsRunning(game) ? runningGame : game;
	focus = FOCUS_DETAIL;
	detailExpanded = false;
	detailStore = 0;
	detailOnStore = detailListOpen = false;
	detailListRow = 0;
	detailConfirmEnd = false;
	detailFade.Jump(0);
	detailScroll.Jump(0);
	// Already sharp when the picture came early
	sharpFade.Jump(ImagesGet(CatalogImageUrl(game.hero, SHARP_PICTURE), SHARP_URGENCY) ? 1.0f : 0.0f);
}

// Changes tab; returns true when the worker has to fetch All games first (only if it failed at the start)
bool SwitchTab(int to) {
	to = (to + TABS) % TABS;
	if (to == tab)
		return false;
	tab = to;
	contentFade.Jump(0);
	ringAlpha.Jump(0);
	if (tab == TAB_SETTINGS) {
		settings = SettingsLoad();
		settingsRow = 0;
	}
	if (tab == TAB_ALL && !allLoaded) {
		FinishMenu(MENU_LOAD_ALL);
		return true;
	}
	return false;
}

void EnterContent() {
	if (tab == TAB_SETTINGS) {
		focus = FOCUS_CATEGORIES;
		return;
	}
	if (tab == TAB_LIBRARY || tab == TAB_ALL) {
		int i = tab == TAB_LIBRARY ? 0 : 1;
		focus = lists[i] && !Matches(i).empty() ? FOCUS_CONTENT : FOCUS_SEARCH;
		return;
	}
	focus = FOCUS_CONTENT;
	const Game* games[HOME_MAX];
	for (int row = 0; row < HOME_ROWS; row++)
		if (HomeRow(row, games)) {
			homeRow = row;
			return;
		}
}

void SaveSettings() {
	if (!SettingsSave(settings))
		Log("Settings: saving failed");
}

void TabsInput(WORD pressed) {
	if (pressed & XINPUT_GAMEPAD_DPAD_LEFT)
		SwitchTab(tab - 1);
	else if (pressed & XINPUT_GAMEPAD_DPAD_RIGHT)
		SwitchTab(tab + 1);
	else if (pressed & (XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_A))
		EnterContent();
}

void SettingsInput(WORD pressed) {
	if (focus == FOCUS_CATEGORIES) {
		if (pressed & XINPUT_GAMEPAD_DPAD_UP) {
			if (settingsCategory == 0)
				focus = FOCUS_TABS;
			else
				settingsCategory--;
		}
		if ((pressed & XINPUT_GAMEPAD_DPAD_DOWN) && settingsCategory < 2)
			settingsCategory++;
		if (pressed & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_DPAD_RIGHT)) {
			focus = FOCUS_ROWS;
			for (int i = 0; i < SETTINGS_ROWS; i++)
				if (CategoryOf(SETTINGS_ROW_IDS[i]) == settingsCategory) {
					settingsRow = i;
					break;
				}
		}
		if (pressed & XINPUT_GAMEPAD_B)
			focus = FOCUS_TABS;
		return;
	}
	// In a category: up and down stay inside it
	if (pressed & (XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN)) {
		int step = (pressed & XINPUT_GAMEPAD_DPAD_UP) ? -1 : 1;
		int i = settingsRow;
		do {
			i = (i + step + SETTINGS_ROWS) % SETTINGS_ROWS;
		} while (CategoryOf(SETTINGS_ROW_IDS[i]) != settingsCategory);
		settingsRow = i;
	}
	SettingsRowId row = SETTINGS_ROW_IDS[settingsRow];
	int step = (pressed & XINPUT_GAMEPAD_DPAD_RIGHT) ? 1 : (pressed & XINPUT_GAMEPAD_DPAD_LEFT) ? -1 : 0;
	if ((pressed & XINPUT_GAMEPAD_A) && (row < ROW_BENCHMARK || row == ROW_SCREENSHOTS || row == ROW_STREAM_PROXY))
		step = 1;
	if (step) {
		switch (row) {
		case ROW_RESOLUTION: settings.resolution = (settings.resolution + step + RESOLUTION_COUNT) % RESOLUTION_COUNT; break;
		case ROW_FPS: settings.fps = settings.fps == 60 ? 30 : 60; break;
		case ROW_BITRATE: {
			int at = 0;
			for (int i = 0; i < BITRATE_CHOICE_COUNT; i++)
				if (BITRATE_CHOICES[i] == settings.maxKbps)
					at = i;
			settings.maxKbps = BITRATE_CHOICES[(at + step + BITRATE_CHOICE_COUNT) % BITRATE_CHOICE_COUNT];
			break;
		}
		case ROW_DEBLOCKING: {
			// Steps Auto, On, Off
			static const int order[3] = { DEBLOCK_AUTO, DEBLOCK_ON, DEBLOCK_OFF };
			int at = 0;
			for (int i = 0; i < 3; i++)
				if (order[i] == settings.deblocking)
					at = i;
			settings.deblocking = order[(at + step + 3) % 3];
			break;
		}
		case ROW_THREADS:
			settings.decodeThreads = (settings.decodeThreads - 1 + step + MAX_DECODE_THREAD_CHOICE) %
				MAX_DECODE_THREAD_CHOICE + 1;
			break;
		case ROW_SERVER: {
			// Steps Auto, then the regions by name
			EnterCriticalSection(&stateLock);
			std::vector<std::string> choices(1, std::string());
			choices.insert(choices.end(), servers.begin(), servers.end());
			std::string provider = serversOf;
			LeaveCriticalSection(&stateLock);
			std::string current = ServerChoice();
			int at = 0;
			for (int i = 0; i < (int)choices.size(); i++)
				if (choices[i] == current)
					at = i;
			int n = (int)choices.size();
			settings.server = choices[(at + step + n) % n];
			settings.serverProvider = settings.server.empty() ? std::string() : provider;
			break;
		}
		case ROW_RECORD: settings.record = !settings.record; break;
		case ROW_SCREENSHOTS: settings.screenshots = !settings.screenshots; break;
		default: break;
		}
	}
	if ((pressed & XINPUT_GAMEPAD_A) && row == ROW_BENCHMARK) {
		SaveSettings();
		focus = FOCUS_CATEGORIES;
		FinishMenu(MENU_BENCHMARK);
		return;
	}
	if (row == ROW_LOGGING && (step || (pressed & XINPUT_GAMEPAD_A)))
		settings.detailedLog = !settings.detailedLog;
	if (row == ROW_STREAM_PROXY && (step || (pressed & XINPUT_GAMEPAD_A))) {
		Proxy proxy;
		std::string error;
		if (ProxyParse(settings.proxy, proxy, error) && proxy.type == PROXY_SOCKS5)
			settings.streamProxy = !settings.streamProxy;
		else {
			settings.streamProxy = false;
			Log("Stream proxy: set proxy=socks5://host:port in settings.txt first");
		}
	}
	// Only with an address in settings.txt; the next request already uses the change
	if (row == ROW_PROXY && (step || (pressed & XINPUT_GAMEPAD_A)) && (settings.useProxy || !settings.proxy.empty())) {
		settings.useProxy = !settings.useProxy;
		std::string error;
		SettingsApplyProxy(settings, error);
	}
	if (row == ROW_UPDATE_CHECK && (step || (pressed & XINPUT_GAMEPAD_A))) {
		settings.checkUpdates = !settings.checkUpdates;
		if (settings.checkUpdates)
			UpdateCheckStart();
	}
	// Nothing installs without this question being answered
	if ((pressed & XINPUT_GAMEPAD_A) && row == ROW_UPDATE && settings.checkUpdates && UpdateInstallable()) {
		SaveSettings();
		updateRow = 0;
		focus = FOCUS_UPDATE;
		return;
	}
	if ((pressed & XINPUT_GAMEPAD_A) && row == ROW_SIGN_OUT) {
		focus = FOCUS_CATEGORIES;
		FinishMenu(MENU_SIGN_OUT);
		return;
	}
	if ((pressed & XINPUT_GAMEPAD_A) && row == ROW_CONNECT) {
		SaveSettings();
		connectRow = 0;
		focus = FOCUS_CONNECT;
		return;
	}
	// The menu comes back on this row with the result in its note
	if ((pressed & XINPUT_GAMEPAD_A) && row == ROW_SYNC) {
		SaveSettings();
		FinishMenu(MENU_SYNC);
		return;
	}
	if (pressed & XINPUT_GAMEPAD_B) {
		SaveSettings();
		focus = FOCUS_CATEGORIES;
	}
}

void KeyboardInput(int i, WORD pressed) {
	if (pressed & XINPUT_GAMEPAD_DPAD_UP)
		keyRow = (keyRow + 4) % 5;
	if (pressed & XINPUT_GAMEPAD_DPAD_DOWN)
		keyRow = (keyRow + 1) % 5;
	if (pressed & XINPUT_GAMEPAD_DPAD_LEFT) {
		if (keyRow == 4)
			keyColumn = keyColumn < 4 ? 7 : keyColumn < 7 ? 0 : 4;
		else
			keyColumn = (keyColumn + 9) % 10;
	}
	if (pressed & XINPUT_GAMEPAD_DPAD_RIGHT) {
		if (keyRow == 4)
			keyColumn = keyColumn < 4 ? 4 : keyColumn < 7 ? 7 : 0;
		else
			keyColumn = (keyColumn + 1) % 10;
	}
	bool done = (pressed & XINPUT_GAMEPAD_B) != 0;
	bool onSpace = keyRow == 4 && keyColumn < 4, onDelete = keyRow == 4 && keyColumn >= 4 && keyColumn < 7;
	if ((pressed & XINPUT_GAMEPAD_X) || ((pressed & XINPUT_GAMEPAD_A) && onDelete)) {
		if (!query[i].empty())
			query[i].erase(query[i].size() - 1);
	} else if ((pressed & XINPUT_GAMEPAD_Y) || ((pressed & XINPUT_GAMEPAD_A) && onSpace)) {
		if (!query[i].empty() && query[i].size() < 40)
			query[i] += ' ';
	} else if (pressed & XINPUT_GAMEPAD_A) {
		if (keyRow == 4)
			done = true;
		else if (query[i].size() < 40)
			query[i] += SEARCH_KEYS[keyRow][keyColumn];
	}
	if (pressed & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_X | XINPUT_GAMEPAD_Y))
		selected[i] = 0;
	if (done)
		focus = FOCUS_SEARCH;
}

void GridInput(int i, WORD pressed) {
	const std::vector<int>& found = Matches(i);
	int count = (int)found.size();
	int& sel = selected[i];
	if (focus == FOCUS_SEARCH) {
		if (pressed & XINPUT_GAMEPAD_DPAD_UP)
			focus = FOCUS_TABS;
		if ((pressed & XINPUT_GAMEPAD_DPAD_DOWN) && count)
			focus = FOCUS_CONTENT;
		if (pressed & XINPUT_GAMEPAD_A)
			focus = FOCUS_KEYBOARD;
		return;
	}
	if (!count) {
		focus = FOCUS_SEARCH;
		return;
	}
	if (pressed & XINPUT_GAMEPAD_DPAD_LEFT)
		sel = sel == 0 ? count - 1 : sel - 1;
	if (pressed & XINPUT_GAMEPAD_DPAD_RIGHT)
		sel = sel == count - 1 ? 0 : sel + 1;
	if (pressed & XINPUT_GAMEPAD_DPAD_UP) {
		if (sel >= COLUMNS)
			sel -= COLUMNS;
		else
			focus = FOCUS_SEARCH;
	}
	if (pressed & XINPUT_GAMEPAD_DPAD_DOWN) {
		if (sel + COLUMNS < count)
			sel += COLUMNS;
		else if (sel / COLUMNS != (count - 1) / COLUMNS)
			sel = count - 1;    // the last row is shorter
	}
	if (pressed & PAGE_UP)
		sel = sel >= 2 * COLUMNS ? sel - 2 * COLUMNS : sel % COLUMNS;
	if (pressed & PAGE_DOWN)
		sel = sel + 2 * COLUMNS < count ? sel + 2 * COLUMNS : count - 1;
	if (pressed & XINPUT_GAMEPAD_A)
		OpenDetail((*lists[i])[found[sel]]);
}

void HomeInput(WORD pressed) {
	const Game* games[HOME_MAX];
	int n = HomeRow(homeRow, games);
	if (pressed & (XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN)) {
		int step = (pressed & XINPUT_GAMEPAD_DPAD_UP) ? -1 : 1;
		int row = homeRow;
		const Game* other[HOME_MAX];
		while (true) {
			row += step;
			if (row < 0) {
				focus = FOCUS_TABS;
				return;
			}
			if (row >= HOME_ROWS)
				return;
			if (HomeRow(row, other))
				break;
		}
		homeRow = row;
		n = HomeRow(homeRow, games);
	}
	int& column = homeColumn[homeRow];
	if (column >= n)
		column = n ? n - 1 : 0;
	if ((pressed & XINPUT_GAMEPAD_DPAD_LEFT) && column > 0)
		column--;
	if ((pressed & XINPUT_GAMEPAD_DPAD_RIGHT) && column + 1 < n)
		column++;
	if ((pressed & XINPUT_GAMEPAD_A) && n)
		OpenDetail(*games[column]);
}

void BrowseInput(WORD pressed) {
	if (focus == FOCUS_CONNECT) {
		if (pressed & XINPUT_GAMEPAD_DPAD_UP)
			connectRow = (connectRow + CONNECT_COUNT - 1) % CONNECT_COUNT;
		if (pressed & XINPUT_GAMEPAD_DPAD_DOWN)
			connectRow = (connectRow + 1) % CONNECT_COUNT;
		if (pressed & XINPUT_GAMEPAD_A) {
			// Back on the Connect account row afterwards, with what happened in its note
			focus = FOCUS_ROWS;
			menuResult.store = CONNECT_STORES[connectRow];
			FinishMenu(MENU_CONNECT);
		} else if (pressed & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_BACK)) {
			focus = FOCUS_ROWS;
		}
		return;
	}
	if (focus == FOCUS_UPDATE) {
		if (pressed & (XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT))
			updateRow ^= 1;
		if (pressed & XINPUT_GAMEPAD_A) {
			focus = FOCUS_ROWS;
			if (updateRow == 1) {
				focus = FOCUS_CATEGORIES;
				FinishMenu(MENU_UPDATE);
			}
		} else if (pressed & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_BACK)) {
			focus = FOCUS_ROWS;
		}
		return;
	}
	if (focus == FOCUS_QUIT) {
		if (pressed & (XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT))
			quitRow ^= 1;
		if (pressed & XINPUT_GAMEPAD_A) {
			focus = quitFrom;
			if (quitRow == 1)
				FinishMenu(MENU_QUIT);
		} else if (pressed & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_BACK)) {
			focus = quitFrom;
		}
		return;
	}
	if (focus == FOCUS_DETAIL) {
		size_t stores = detailGame.stores.size();
		if (detailConfirmEnd) {
			if (pressed & (XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT))
				detailConfirmRow ^= 1;
			if (pressed & XINPUT_GAMEPAD_A) {
				detailConfirmEnd = false;
				if (detailConfirmRow == 1)
					FinishMenu(MENU_PLAY);
			} else if (pressed & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_BACK)) {
				detailConfirmEnd = false;
			}
			return;
		}
		if (detailListOpen) {
			if ((pressed & XINPUT_GAMEPAD_DPAD_UP) && detailListRow > 0) {
				detailListRow--;
			} else if ((pressed & XINPUT_GAMEPAD_DPAD_DOWN) && detailListRow + 1 < stores) {
				detailListRow++;
			} else if (pressed & XINPUT_GAMEPAD_A) {
				// PLAY launches the chosen store's version
				detailStore = detailListRow;
				detailGame.appId = detailGame.stores[detailStore].appId;
				detailGame.store = detailGame.stores[detailStore].store;
				detailListOpen = false;
			} else if (pressed & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_BACK)) {
				detailListOpen = false;
			}
			return;
		}
		if ((pressed & XINPUT_GAMEPAD_DPAD_RIGHT) && stores > 1) {
			detailOnStore = true;
		} else if (pressed & XINPUT_GAMEPAD_DPAD_LEFT) {
			detailOnStore = false;
		} else if ((pressed & XINPUT_GAMEPAD_A) && detailOnStore) {
			detailListOpen = true;
			detailListRow = detailStore;
		} else if (pressed & XINPUT_GAMEPAD_A) {
			// Another game while one is left running asks first: starting it ends that one
			if (haveRunningGame && detailGame.appId != runningAppId) {
				detailConfirmEnd = true;
				detailConfirmRow = 0;
			} else {
				FinishMenu(MENU_PLAY);
			}
		} else if (pressed & XINPUT_GAMEPAD_DPAD_DOWN) {
			detailExpanded = true;
		} else if (pressed & XINPUT_GAMEPAD_DPAD_UP) {
			detailExpanded = false;
		} else if (pressed & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_BACK)) {
			if (detailExpanded)
				detailExpanded = false;
			else
				focus = FOCUS_CONTENT;
		}
		return;
	}
	int i = tab == TAB_LIBRARY ? 0 : 1;
	if (focus == FOCUS_KEYBOARD) {
		KeyboardInput(i, pressed);
		return;
	}
	// LB and RB change tabs from anywhere, Y searches, Back asks about quitting
	if (pressed & (XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_RIGHT_SHOULDER)) {
		if (focus == FOCUS_ROWS)
			SaveSettings();
		focus = FOCUS_TABS;
		SwitchTab(tab + ((pressed & XINPUT_GAMEPAD_RIGHT_SHOULDER) ? 1 : -1));
		return;
	}
	if (pressed & XINPUT_GAMEPAD_Y) {
		// The current list's search, or the library's from Home and Settings
		if (focus == FOCUS_ROWS)
			SaveSettings();
		if (tab != TAB_LIBRARY && tab != TAB_ALL && SwitchTab(TAB_LIBRARY))
			return;
		focus = FOCUS_KEYBOARD;
		return;
	}
	if ((pressed & XINPUT_GAMEPAD_BACK) && focus != FOCUS_ROWS && focus != FOCUS_CATEGORIES) {
		quitFrom = focus;
		quitRow = 0;
		focus = FOCUS_QUIT;
		return;
	}
	if (focus == FOCUS_TABS) {
		TabsInput(pressed);
	} else if (focus == FOCUS_CATEGORIES || focus == FOCUS_ROWS) {
		SettingsInput(pressed);
	} else if (tab == TAB_HOME) {
		HomeInput(pressed);
	} else if ((tab == TAB_LIBRARY || tab == TAB_ALL) && lists[i]) {
		if ((pressed & XINPUT_GAMEPAD_B) && focus == FOCUS_SEARCH && !query[i].empty())
			query[i].clear();
		else
			GridInput(i, pressed);
	}
}

}  // namespace

bool UiInit() {
	InitializeCriticalSection(&stateLock);
	menuDone = CreateEvent(NULL, FALSE, FALSE, NULL);
	Direct3D* d3d = Direct3DCreate9(D3D_SDK_VERSION);
	if (!d3d)
		return false;
	// A 1080p back buffer when the console outputs 1080, else 720p; the UI scales from its 1920x1080 layout
	XVIDEO_MODE mode;
	XGetVideoMode(&mode);
	if (mode.fIsHiDef && mode.dwDisplayHeight >= 1080) {
		backWidth = 1920;
		backHeight = 1080;
	}
	D3DPRESENT_PARAMETERS pp;
	ZeroMemory(&pp, sizeof(pp));
	pp.BackBufferWidth = backWidth;
	pp.BackBufferHeight = backHeight;
	pp.BackBufferFormat = D3DFMT_X8R8G8B8;
	pp.BackBufferCount = 1;
	pp.MultiSampleType = D3DMULTISAMPLE_NONE;
	pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
	pp.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
	if (FAILED(d3d->CreateDevice(0, D3DDEVTYPE_HAL, nullptr, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &device)))
		return false;
	Log("Display: %ux%u output, %dx%d back buffer", mode.dwDisplayWidth, mode.dwDisplayHeight, backWidth, backHeight);

	static const D3DVERTEXELEMENT9 elements[] = {
		{ 0, 0, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
		{ 0, 8, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
		D3DDECL_END()
	};
	if (FAILED(device->CreateVertexDeclaration(elements, &declaration)))
		return false;
	ID3DXBuffer* code = Compile(vsSource, "vs_3_0");
	if (!code || FAILED(device->CreateVertexShader((const DWORD*)code->GetBufferPointer(), &vertexShader)))
		return false;
	code->Release();
	code = Compile(yuvSource, "ps_3_0");
	if (!code || FAILED(device->CreatePixelShader((const DWORD*)code->GetBufferPointer(), &yuvShader)))
		return false;
	code->Release();
	if (!Draw::Init(device))
		return false;
	ImagesInit(device);

	device->SetRenderState(D3DRS_HALFPIXELOFFSET, TRUE);
	device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
	device->SetRenderState(D3DRS_ZENABLE, FALSE);
	device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
	return true;
}

namespace {

void CopyPlane(D3DTexture* texture, const unsigned char* source, int pitch, int width, int height) {
	D3DLOCKED_RECT locked;
	if (FAILED(texture->LockRect(0, &locked, nullptr, 0)))
		return;
	for (int y = 0; y < height; y++)
		memcpy((BYTE*)locked.pBits + y * locked.Pitch, source + y * pitch, width);
	texture->UnlockRect(0);
}

// Uploads the newest decoded picture when there is one, returns false while there's no video yet
bool UploadVideo() {
	VideoFrame frame;
	if (!VideoLockFrame(frame, videoNumber))
		return videoSet >= 0;
	if (frame.width != videoWidth || frame.height != videoHeight) {
		for (int set = 0; set < 2; set++)
			for (int plane = 0; plane < 3; plane++) {
				if (videoTextures[set][plane])
					videoTextures[set][plane]->Release();
				int divisor = plane ? 2 : 1;
				device->CreateTexture(frame.width / divisor, frame.height / divisor, 1, 0, D3DFMT_LIN_L8, 0,
					&videoTextures[set][plane], nullptr);
			}
		videoWidth = frame.width;
		videoHeight = frame.height;
		videoSet = -1;
		videoNumber = 0;
	}
	if (frame.number != videoNumber) {
		int set = videoSet < 0 ? 0 : videoSet ^ 1;
		for (int plane = 0; plane < 3; plane++) {
			int divisor = plane ? 2 : 1;
			if (videoTextures[set][plane])
				CopyPlane(videoTextures[set][plane], frame.planes[plane], frame.pitches[plane], frame.width / divisor,
					frame.height / divisor);
		}
		videoSet = set;
		videoNumber = frame.number;
		videoFullRange = frame.fullRange;
		videoBt601 = frame.bt601;
	}
	VideoUnlockFrame();
	return videoSet >= 0;
}

void SetSampling(int sampler, D3DTEXTUREFILTERTYPE filter) {
	device->SetSamplerState(sampler, D3DSAMP_MINFILTER, filter);
	device->SetSamplerState(sampler, D3DSAMP_MAGFILTER, filter);
	device->SetSamplerState(sampler, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
	device->SetSamplerState(sampler, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
	device->SetSamplerState(sampler, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
}

}  // namespace

void UiFrame() {
	static DWORD lastFrame;
	DWORD now = Ms();
	if (lastFrame && videoSet >= 0)
		VideoNoteRender(now - lastFrame);
	dt = lastFrame ? (now - lastFrame) / 1000.0f : 1 / 60.0f;
	if (dt > 0.1f)
		dt = 0.1f;
	lastFrame = now;
	// Textures written now were last drawn two frames ago, wait until the GPU is done with them
	device->BlockUntilIdle();
	ImagesFrame();
	bool video = UploadVideo();
	if (video && g_streaming && !videoSince)
		videoSince = now ? now : 1;
	if (!g_streaming)
		videoSince = 0;

	device->Clear(0, nullptr, D3DCLEAR_TARGET, video ? 0xFF000000 : BG, 1.0f, 0);
	if (video) {
		Vertex quad[4] = {
			{ -1, 1, 0, 0 }, { 1, 1, 1, 0 }, { -1, -1, 0, 1 }, { 1, -1, 1, 1 },
		};
		device->SetVertexDeclaration(declaration);
		device->SetVertexShader(vertexShader);
		device->SetPixelShader(yuvShader);
		SetYuvConstants();
		for (int plane = 0; plane < 3; plane++) {
			SetSampling(plane, D3DTEXF_LINEAR);
			device->SetTexture(plane, videoTextures[videoSet][plane]);
		}
		device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(Vertex));
		for (int plane = 1; plane < 3; plane++)
			device->SetTexture(plane, nullptr);
	}

	Draw::Begin(backWidth, backHeight);
	if (video && g_streaming) {
		OverlayView view = OverlayGetView();
		DrawMenu(view);
		if (view.keyboard)
			DrawKeyboard(view);
		DrawExitConfirm(view);
		if (CursorHint(view))
			DrawCursorHint();
		if (StartTip(view))
			DrawStartTip();
	} else if (!video) {
		if (menuActive) {
			if (focus == FOCUS_DETAIL)
				DrawDetail();
			else
				DrawBrowse();
		} else {
			char statusCopy[320], urlCopy[200], codeCopy[32];
			std::vector<std::string> loginsCopy;
			int choiceCopy, recommendedCopy;
			EnterCriticalSection(&stateLock);
			strcpy(statusCopy, status);
			strcpy(urlCopy, codeUrl);
			strcpy(codeCopy, code);
			loginsCopy = providerNames;
			choiceCopy = providerChoice;
			recommendedCopy = providerRecommended;
			LeaveCriticalSection(&stateLock);
			std::string store, url, line;
			EnterCriticalSection(&stateLock);
			store = linkStore;
			url = linkUrl;
			line = linkLine;
			LeaveCriticalSection(&stateLock);
			EnterCriticalSection(&stateLock);
			bool picking = pickingProvider;
			LeaveCriticalSection(&stateLock);
			if (picking)
				DrawProviderPicker(loginsCopy, choiceCopy, recommendedCopy);
			else if (!url.empty())
				DrawLink(store, url, line);
			else if (codeCopy[0])
				DrawSignIn(urlCopy, codeCopy, statusCopy, loginsCopy, choiceCopy, recommendedCopy);
			else
				DrawStatus(statusCopy);
		}
	}
#if GFN_DEVELOPER_OPTIONS
	DrawScreenshotToast();
#endif
	Draw::End();
	device->Present(nullptr, nullptr, nullptr, nullptr);
#if GFN_DEVELOPER_OPTIONS
	if (screenshotWanted) {
		screenshotWanted = false;
		SaveScreenshot();
	}
#endif
}

void UiScreenshot() {
#if GFN_DEVELOPER_OPTIONS
	// Read when it's pressed: the setting can change in Settings, and a click is rare
	if (SettingsLoad().screenshots)
		screenshotWanted = true;
#endif
}

void UiSetStatus(const char* text) {
	EnterCriticalSection(&stateLock);
	strncpy(status, text, sizeof(status) - 1);
	status[sizeof(status) - 1] = 0;
	LeaveCriticalSection(&stateLock);
}

void UiSetRunning(const std::string& appId) {
	runningAppId = appId;    // read by the render thread only while the menu runs, after this
}

void UiSetPlaying(const char* title) {
	EnterCriticalSection(&stateLock);
	strncpy(playingTitle, title, sizeof(playingTitle) - 1);
	playingTitle[sizeof(playingTitle) - 1] = 0;
	playingSince = Ms();
	LeaveCriticalSection(&stateLock);
}

void UiShowCode(const char* url, const char* text) {
	EnterCriticalSection(&stateLock);
	strncpy(codeUrl, url, sizeof(codeUrl) - 1);
	codeUrl[sizeof(codeUrl) - 1] = 0;
	strncpy(code, text, sizeof(code) - 1);
	code[sizeof(code) - 1] = 0;
	LeaveCriticalSection(&stateLock);
}

std::string UiStoreName(const std::string& store) {
	return StoreName(store);
}

void UiSetServers(const std::string& provider, const std::vector<std::string>& names) {
	EnterCriticalSection(&stateLock);
	serversOf = provider;
	servers = names;
	LeaveCriticalSection(&stateLock);
}

void UiSetLinkedStores(const std::vector<std::string>& stores) {
	EnterCriticalSection(&stateLock);
	linkedStores = stores;
	LeaveCriticalSection(&stateLock);
}

void UiSetConnectNote(const std::string& note) {
	EnterCriticalSection(&stateLock);
	connectNote = note;
	LeaveCriticalSection(&stateLock);
}

void UiShowLink(const std::string& storeName, const std::string& url, const std::string& line) {
	EnterCriticalSection(&stateLock);
	if (linkUrl.empty())
		linkCancelled = false;
	linkStore = storeName;
	linkUrl = url;
	linkLine = line;
	LeaveCriticalSection(&stateLock);
}

bool UiLinkCancelled() {
	return linkCancelled;
}

void UiSetSyncNote(const std::string& note) {
	EnterCriticalSection(&stateLock);
	syncNote = note;
	LeaveCriticalSection(&stateLock);
}

void UiSetProviders(const std::vector<std::string>& names, int selected, int recommended) {
	EnterCriticalSection(&stateLock);
	providerNames = names;
	providerChoice = selected;
	providerRecommended = recommended;
	LeaveCriticalSection(&stateLock);
}

int UiPickProvider(const std::vector<std::string>& names, int selected, int recommended) {
	EnterCriticalSection(&stateLock);
	providerNames = names;
	providerChoice = selected;
	providerRecommended = recommended;
	providerPicked = false;
	codeBack = false;
	pickingProvider = true;
	LeaveCriticalSection(&stateLock);
	while (!providerPicked && !g_quitRequested)
		Sleep(50);
	EnterCriticalSection(&stateLock);
	pickingProvider = false;
	int choice = providerPicked ? providerChoice : -1;
	LeaveCriticalSection(&stateLock);
	return choice;
}

bool UiCodeBack() {
	if (!codeBack)
		return false;
	codeBack = false;
	return true;
}

int UiProviderChoice() {
	EnterCriticalSection(&stateLock);
	int choice = providerChoice;
	LeaveCriticalSection(&stateLock);
	return choice;
}

void UiHideCode() {
	EnterCriticalSection(&stateLock);
	code[0] = 0;
	codeUrl[0] = 0;
	LeaveCriticalSection(&stateLock);
}

MenuResult UiChooseGame(const std::vector<Game>* library, const std::vector<Game>* all, bool loaded) {
	lists[0] = library;
	lists[1] = all;
	allLoaded = loaded;
	MenuResult result;
	result.resume = false;
	// The running game from the lists, its running store first, so PLAY resumes that one
	haveRunningGame = false;
	for (int l = 0; l < 2 && !haveRunningGame && !runningAppId.empty(); l++)
		for (size_t g = 0; lists[l] && g < lists[l]->size() && !haveRunningGame; g++)
			if (IsRunning((*lists[l])[g])) {
				runningGame = (*lists[l])[g];
				haveRunningGame = true;
			}
	if (!runningAppId.empty() && !haveRunningGame) {
		// Not in the lists (a light catalog, or a game the catalog left out): a plain tile still resumes it
		runningGame = Game();
		runningGame.title = "Your game";
		haveRunningGame = true;
	}
	if (haveRunningGame) {
		runningGame.appId = runningAppId;
		for (size_t s = 0; s < runningGame.stores.size(); s++)
			if (runningGame.stores[s].appId == runningAppId) {
				GameStore store = runningGame.stores[s];
				runningGame.stores.erase(runningGame.stores.begin() + s);
				runningGame.stores.insert(runningGame.stores.begin(), store);
				break;
			}
		if (!runningGame.stores.empty())
			runningGame.store = runningGame.stores[0].store;
	}
	// Home opens on it, once: this comes back after the All games tab loads
	static bool openedOnRunning;
	if (haveRunningGame && !openedOnRunning) {
		openedOnRunning = true;
		tab = TAB_HOME;
		focus = FOCUS_CONTENT;
		homeRow = 0;
		homeColumn[0] = 0;
	}
	// An empty library opens on all games
	if (tab == TAB_LIBRARY && library && library->empty()) {
		tab = TAB_ALL;
		if (!loaded) {
			result.action = MENU_LOAD_ALL;
			return result;
		}
	}
	menuResult = MenuResult();
	ResetEvent(menuDone);
	menuActive = true;
	WaitForSingleObject(menuDone, INFINITE);
	// The image loader may be mid-download; the network is the worker's again after it
	ImagesWaitIdle();
	return menuResult;
}

bool UiMenuActive() {
	return menuActive;
}

void UiInput(const XINPUT_GAMEPAD& pad) {
	// The left stick acts as the d-pad, the triggers page
	WORD buttons = pad.wButtons;
	const SHORT dead = 16000;
	if (pad.sThumbLY > dead)
		buttons |= XINPUT_GAMEPAD_DPAD_UP;
	if (pad.sThumbLY < -dead)
		buttons |= XINPUT_GAMEPAD_DPAD_DOWN;
	if (pad.sThumbLX > dead)
		buttons |= XINPUT_GAMEPAD_DPAD_RIGHT;
	if (pad.sThumbLX < -dead)
		buttons |= XINPUT_GAMEPAD_DPAD_LEFT;
	if (pad.bLeftTrigger > 128)
		buttons |= PAGE_UP;
	if (pad.bRightTrigger > 128)
		buttons |= PAGE_DOWN;
	DWORD now = Ms();
	WORD pressed = buttons & ~lastButtons;
	if (buttons != lastButtons) {
		pressedAt = repeatedAt = now;
	} else if (buttons && now - pressedAt >= REPEAT_DELAY_MS && now - repeatedAt >= REPEAT_MS) {
		// Only movement repeats
		pressed = buttons & (XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_LEFT |
			XINPUT_GAMEPAD_DPAD_RIGHT | PAGE_UP | PAGE_DOWN);
		repeatedAt = now;
	}
	lastButtons = buttons;
	// The login list: up and down, A signs in with it. B on the code screen goes back to the list.
	if (!menuActive && pressed) {
		EnterCriticalSection(&stateLock);
		int count = (int)providerNames.size();
		if (pickingProvider && count) {
			if (pressed & XINPUT_GAMEPAD_DPAD_UP)
				providerChoice = (providerChoice + count - 1) % count;
			if (pressed & XINPUT_GAMEPAD_DPAD_DOWN)
				providerChoice = (providerChoice + 1) % count;
			if (pressed & XINPUT_GAMEPAD_A) {
				pickingProvider = false;
				providerPicked = true;
			}
		} else if (code[0] && count > 1 && (pressed & XINPUT_GAMEPAD_B)) {
			codeBack = true;
		}
		LeaveCriticalSection(&stateLock);
	}
	if (!menuActive && (pressed & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_BACK))) {
		EnterCriticalSection(&stateLock);
		if (!linkUrl.empty())
			linkCancelled = true;
		LeaveCriticalSection(&stateLock);
	}
	if (!menuActive || !pressed)
		return;
	BrowseInput(pressed);
}
