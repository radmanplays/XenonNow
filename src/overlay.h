#pragma once
#if defined(XENONNOW_XSDK)
#include "../xsdk/platform_legacy_xsdk.h"
#else
#include "platform.h"
#endif
#include "input.h"
#include <string>

// What the controller does during a stream: the game's gamepad (the default), a mouse cursor, or an on-screen
// keyboard. Back + Start opens a menu over the stream to switch between them, leave the game running or exit it.

// Sends one input packet, returns false if it couldn't
typedef bool (*InputSend)(void* context, const std::string& packet);

// Network thread, when a stream starts: the stream's size, for keeping the drawn cursor inside it
void OverlayReset(int streamWidth, int streamHeight);
// Network thread, for each controller reading: sends mouse and key packets itself and fills toGame with what the game's
// gamepad should see (neutral while a menu, the cursor or the keyboard has the controller)
void OverlayHandle(const XINPUT_GAMEPAD& pad, const InputEncoder& encoder, InputSend send, void* context,
	XINPUT_GAMEPAD& toGame);

// For drawing, render thread
const int KEYBOARD_ROWS = 6, KEYBOARD_COLUMNS = 12;
const int KEYBOARD_SPECIAL_ROW = 4;    // Shift, Space, Enter, arrows...; Insert, End, Page Up/Down and F keys below it
const int MENU_ROWS = 5;    // back to game, mouse, keyboard, leave game running, exit game
struct OverlayView {
	bool menu;              // the Back + Start menu is open
	int menuRow;
	bool cursor;            // the controller is a mouse (the pointer is GeForce NOW's own, in the video)
	DWORD cursorOnAt;       // when cursor mode was turned on, for showing its controls for a moment
	bool keyboard;          // the on-screen keyboard is open
	int keyRow, keyColumn;
	bool shift, ctrl, alt;  // one-shot modifiers for the next key
	bool confirmExit;       // the "Exit game?" question is open
	int confirmRow;         // 0 keep playing, 1 exit
};
OverlayView OverlayGetView();
// The label of a keyboard key as drawn, with Shift applied to letters and symbols
const char* OverlayKeyLabel(int row, int column, bool shift);
const char* OverlayMenuLabel(int row, const OverlayView& view);
