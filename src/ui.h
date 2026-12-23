#pragma once
#if defined(XENONNOW_XSDK)
#include "../xsdk/platform_legacy_xsdk.h"
#else
#include "platform.h"
#endif
#include "catalog.h"
#include <string>
#include <vector>

// A text screen on Direct3D: a title, a status line, the sign-in code when there is one, and the log; or the game list
// and settings menus
bool UiInit();
void UiFrame();
void UiShutdown();
// Developer option: saves the next frame to game:\screenshots\XenonNow-NNNN.png (does nothing in a release build)
void UiScreenshot();

// Thread safe, called from the worker
void UiSetStatus(const char* status);
void UiShowCode(const char* url, const char* code);
void UiHideCode();
// The logins sign-in offers (NVIDIA and the GeForce NOW partners). UiPickProvider shows them as a list first and
// waits for one to be picked with A (or for quitting, then it returns -1). UiSetProviders with an empty list forgets
// them. UiCodeBack: B was pressed on the code screen, to pick another login.
void UiSetProviders(const std::vector<std::string>& names, int selected, int recommended);
int UiPickProvider(const std::vector<std::string>& names, int selected, int recommended);
int UiProviderChoice();
bool UiCodeBack();
// The game being started, for the in-game menu
void UiSetPlaying(const char* title);

// The game list. The worker calls UiChooseGame and waits while the render thread runs the menu from controller input
// (UiInput). The lists stay the worker's and unchanged while it waits.
enum MenuAction {
	MENU_PLAY,        // appId and title are set
	MENU_LOAD_ALL,    // the All games tab was opened before that list was fetched
	MENU_SIGN_OUT,
	MENU_UPDATE,      // the player confirmed installing the newer release (update.h)
	MENU_SYNC,        // Settings, Sync library: the worker syncs the linked stores and comes back to the menu
	MENU_CONNECT,     // Settings, Connect account: store is set, the worker links it and comes back to the menu
	MENU_BENCHMARK,   // run the decoder benchmark on game:\record.avc (developer option)
	MENU_QUIT
};
struct MenuResult {
	MenuAction action;
	std::string appId, title;
	bool resume;      // MENU_PLAY: pick up the session left running (UiSetRunning) instead of starting one
	std::string store;    // MENU_CONNECT: EPIC, UPLAY, XBOX...
};
// The game left running in the cloud (its appId, empty if none), before UiChooseGame: it goes first on Home and its page
// offers RESUME
void UiSetRunning(const std::string& appId);
// What the last library sync did, for its row in Settings
void UiSetSyncNote(const std::string& note);
// Connect account: the stores already linked (STEAM, UPLAY...), and what the last link did
void UiSetLinkedStores(const std::vector<std::string>& stores);
// The server regions the login's provider offers (catalog.h, Region), for Settings, Stream, Server: Auto, then these.
// provider is the login's (NVIDIA, ABYA...): a region saved under another provider shows as Auto.
void UiSetServers(const std::string& provider, const std::vector<std::string>& names);
void UiSetConnectNote(const std::string& note);
// The screen with the store's sign-in page as a QR code, while the worker waits for the link. B cancels it, which
// UiLinkCancelled reports. An empty url hides it.
void UiShowLink(const std::string& storeName, const std::string& url, const std::string& line);
bool UiLinkCancelled();
// The store's name as people know it (STEAM: Steam)
std::string UiStoreName(const std::string& store);
MenuResult UiChooseGame(const std::vector<Game>* library, const std::vector<Game>* all, bool allLoaded);
// Render thread: whether the menu has the controller, and the first connected controller's state each frame
bool UiMenuActive();
void UiInput(const XINPUT_GAMEPAD& pad);
