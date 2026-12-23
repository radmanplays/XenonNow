#include "overlay.h"
#include <math.h>
#include <string.h>

namespace {

// Keyboard: characters in the first four rows (lowercase or unshifted), special keys in the last two rows and at the end
// of the fourth
const char* const CHARACTERS[4] = { "1234567890-=", "qwertyuiop[]", "asdfghjkl;'\\", "zxcvbnm,./`" };
const char* const SHIFTED[4] = { "!@#$%^&*()_+", "QWERTYUIOP{}", "ASDFGHJKL:\"|", "ZXCVBNM<>?~" };

enum Special { NONE, BACKSPACE, SHIFT, SPACE, ENTER, TAB, ESCAPE, LEFT, UP, DOWN, RIGHT, DEL, HOME, CLOSE, INSERT, END,
	PAGE_UP, PAGE_DOWN, F1, F2, F3, F4, F5, F9, F11, F12, CTRL, ALT };
const Special SPECIAL_ROW[KEYBOARD_COLUMNS] = { SHIFT, CTRL, ALT, SPACE, ENTER, TAB, ESCAPE, LEFT, UP, DOWN, RIGHT, DEL };
const Special EXTRA_ROW[KEYBOARD_COLUMNS] = { HOME, END, INSERT, PAGE_UP, PAGE_DOWN, F1, F2, F3, F4, F5, F11, F12 };
// UTF-8: the arrows are in the UI font. ui.cpp draws Backspace as an icon.
const char* const SPECIAL_LABELS[] = { "", "Backspace", "Shift", "Space", "Enter", "Tab", "Esc", "â", "â",
	"â", "â", "Del", "Home", "Close", "Ins", "End", "PgUp", "PgDn", "F1", "F2", "F3", "F4", "F5", "F9",
	"F11", "F12", "Ctrl", "Alt" };
// Windows virtual key and set 1 scancode of each special key (as OpenNOW-vita sends them)
const KeyStroke SPECIAL_KEYS[] = {
	{ 0, 0, 0 }, { 0x08, 0x0E, 0 }, { 0, 0, 0 }, { 0x20, 0x39, 0 }, { 0x0D, 0x1C, 0 }, { 0x09, 0x0F, 0 },
	{ 0x1B, 0x01, 0 }, { 0x25, 0x4B, 0 }, { 0x26, 0x48, 0 }, { 0x28, 0x50, 0 }, { 0x27, 0x4D, 0 }, { 0x2E, 0x53, 0 },
	{ 0x24, 0x47, 0 }, { 0, 0, 0 }, { 0x2D, 0x52, 0 }, { 0x23, 0x4F, 0 }, { 0x21, 0x49, 0 }, { 0x22, 0x51, 0 },
	{ 0x70, 0x3B, 0 }, { 0x71, 0x3C, 0 }, { 0x72, 0x3D, 0 }, { 0x73, 0x3E, 0 }, { 0x74, 0x3F, 0 }, { 0x78, 0x43, 0 },
	{ 0x7A, 0x57, 0 }, { 0x7B, 0x58, 0 }, { 0x11, 0x1D, 0 }, { 0x12, 0x38, 0 },
};

// Stick handling: below the dead zone is nothing; the cursor speed grows with the square of the deflection
const float DEAD_ZONE = 7849.0f;
const float CURSOR_SPEED = 1400.0f;    // mouse counts a second at full deflection, left stick
const float FINE_SPEED = 300.0f;       // right stick, for small adjustments
const SHORT MENU_STICK = 16000;
const DWORD REPEAT_DELAY_MS = 400, REPEAT_MS = 90;

CRITICAL_SECTION lock;
bool lockReady;
OverlayView view;

// Network thread only
int width = 960, height = 544;
WORD last;              // buttons (with the left stick as the d-pad) at the last reading
WORD swallow;           // buttons held when the controller changed hands, kept from the game until released
DWORD pressedAt, repeatedAt, lastMove;
float pendingX, pendingY;
bool mouseDown[4];
WORD arrowsDown;        // d-pad arrows held as keys in cursor mode

Special SpecialAt(int row, int column) {
	if (row == KEYBOARD_SPECIAL_ROW)
		return SPECIAL_ROW[column];
	if (row == KEYBOARD_SPECIAL_ROW + 1)
		return EXTRA_ROW[column];
	if (row == 3 && column == KEYBOARD_COLUMNS - 1)
		return BACKSPACE;
	return NONE;
}

float Axis(SHORT value) {
	float v = (float)value;
	float magnitude = fabsf(v);
	if (magnitude < DEAD_ZONE)
		return 0;
	float scaled = (magnitude - DEAD_ZONE) / (32767.0f - DEAD_ZONE);
	if (scaled > 1)
		scaled = 1;
	return (v < 0 ? -1 : 1) * scaled * scaled;
}

void Send(InputSend send, void* context, const std::string& packet) {
	if (!send(context, packet))
		Log("Overlay: an input packet wasn't sent");
}

void TapKey(const InputEncoder& encoder, InputSend send, void* context, const KeyStroke& key) {
	Send(send, context, InputKey(encoder, key, true));
	Send(send, context, InputKey(encoder, key, false));
}

void SetMouse(const InputEncoder& encoder, InputSend send, void* context, MouseButton button, bool down) {
	if (mouseDown[button] == down)
		return;
	mouseDown[button] = down;
	Send(send, context, InputMouseButton(encoder, button, down));
}

const WORD ARROW_BUTTONS[4] = { XINPUT_GAMEPAD_DPAD_LEFT, XINPUT_GAMEPAD_DPAD_UP, XINPUT_GAMEPAD_DPAD_DOWN,
	XINPUT_GAMEPAD_DPAD_RIGHT };
const Special ARROW_KEYS[4] = { LEFT, UP, DOWN, RIGHT };

// Lets go of anything the cursor mode holds down, before the controller goes elsewhere
void ReleaseAll(const InputEncoder& encoder, InputSend send, void* context) {
	SetMouse(encoder, send, context, MOUSE_LEFT, false);
	SetMouse(encoder, send, context, MOUSE_RIGHT, false);
	SetMouse(encoder, send, context, MOUSE_MIDDLE, false);
	for (int i = 0; i < 4; i++)
		if (arrowsDown & ARROW_BUTTONS[i]) {
			Send(send, context, InputKey(encoder, SPECIAL_KEYS[ARROW_KEYS[i]], false));
			arrowsDown &= ~ARROW_BUTTONS[i];
		}
}

void TypeKey(const InputEncoder& encoder, InputSend send, void* context, OverlayView& v) {
	Special special = SpecialAt(v.keyRow, v.keyColumn);
	if (special == SHIFT) {
		v.shift = !v.shift;
		return;
	}
	if (special == CTRL) {
		v.ctrl = !v.ctrl;
		return;
	}
	if (special == ALT) {
		v.alt = !v.alt;
		return;
	}
	if (special == CLOSE) {
		v.keyboard = false;
		return;
	}
	KeyStroke key;
	if (special != NONE) {
		key = SPECIAL_KEYS[special];
	} else {
		char c = (v.shift ? SHIFTED : CHARACTERS)[v.keyRow][v.keyColumn];
		if (!InputKeyForChar(c, key))
			return;
		v.shift = false;    // like a phone keyboard, Shift is for one key
	}
	// Ctrl and Alt are for one key too: held down around it, and in its modifier bits
	key.modifiers |= (v.ctrl ? KEY_CTRL : 0) | (v.alt ? KEY_ALT : 0);
	if (v.ctrl)
		Send(send, context, InputKey(encoder, SPECIAL_KEYS[CTRL], true));
	if (v.alt)
		Send(send, context, InputKey(encoder, SPECIAL_KEYS[ALT], true));
	TapKey(encoder, send, context, key);
	if (v.alt)
		Send(send, context, InputKey(encoder, SPECIAL_KEYS[ALT], false));
	if (v.ctrl)
		Send(send, context, InputKey(encoder, SPECIAL_KEYS[CTRL], false));
	v.ctrl = v.alt = false;
}

void MoveCursor(const XINPUT_GAMEPAD& pad, OverlayView& v, float seconds) {
	(void)v;
	float dx = Axis(pad.sThumbLX) * CURSOR_SPEED + Axis(pad.sThumbRX) * FINE_SPEED;
	float dy = -(Axis(pad.sThumbLY) * CURSOR_SPEED + Axis(pad.sThumbRY) * FINE_SPEED);
	pendingX += dx * seconds;
	pendingY += dy * seconds;
}

}  // namespace

void OverlayReset(int streamWidth, int streamHeight) {
	if (!lockReady) {
		InitializeCriticalSection(&lock);
		lockReady = true;
	}
	EnterCriticalSection(&lock);
	memset(&view, 0, sizeof(view));
	LeaveCriticalSection(&lock);
	width = streamWidth;
	height = streamHeight;
	last = swallow = arrowsDown = 0;
	pendingX = pendingY = 0;
	memset(mouseDown, 0, sizeof(mouseDown));
	lastMove = Ms();
}

void OverlayHandle(const XINPUT_GAMEPAD& pad, const InputEncoder& encoder, InputSend send, void* context,
	XINPUT_GAMEPAD& toGame) {
	if (!lockReady)
		OverlayReset(width, height);
	EnterCriticalSection(&lock);
	OverlayView v = view;
	LeaveCriticalSection(&lock);

	DWORD now = Ms();
	float seconds = (now - lastMove) / 1000.0f;
	if (seconds > 0.1f)
		seconds = 0.1f;
	lastMove = now;

	WORD buttons = pad.wButtons;
	bool menuNavigation = v.menu || v.keyboard || v.confirmExit;
	if (menuNavigation) {
		if (pad.sThumbLY > MENU_STICK)
			buttons |= XINPUT_GAMEPAD_DPAD_UP;
		if (pad.sThumbLY < -MENU_STICK)
			buttons |= XINPUT_GAMEPAD_DPAD_DOWN;
		if (pad.sThumbLX > MENU_STICK)
			buttons |= XINPUT_GAMEPAD_DPAD_RIGHT;
		if (pad.sThumbLX < -MENU_STICK)
			buttons |= XINPUT_GAMEPAD_DPAD_LEFT;
	}
	WORD pressed = buttons & ~last;
	if (buttons != last) {
		pressedAt = repeatedAt = now;
	} else if (menuNavigation && now - pressedAt >= REPEAT_DELAY_MS && now - repeatedAt >= REPEAT_MS) {
		pressed = buttons & (XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_LEFT |
			XINPUT_GAMEPAD_DPAD_RIGHT);
		repeatedAt = now;
	}
	last = buttons;
	swallow &= pad.wButtons;

	const WORD combo = XINPUT_GAMEPAD_BACK | XINPUT_GAMEPAD_START;
	bool comboPressed = (buttons & combo) == combo && (pressed & combo);
	bool wasGamepad = !v.menu && !v.cursor && !v.keyboard && !v.confirmExit;

	if (comboPressed) {
		ReleaseAll(encoder, send, context);
		v.menu = !v.menu && !v.confirmExit;
		v.menuRow = 0;
		v.confirmExit = false;
		swallow = pad.wButtons;
	} else if (v.confirmExit) {
		// "Exit game?": Keep playing or Exit game
		if (pressed & (XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT))
			v.confirmRow ^= 1;
		if (pressed & XINPUT_GAMEPAD_A) {
			if (v.confirmRow == 1) {
				Log("Overlay: exit game");
				g_quitRequested = true;
			}
			v.confirmExit = false;
			swallow = pad.wButtons;
		} else if (pressed & XINPUT_GAMEPAD_B) {
			v.confirmExit = false;
			swallow = pad.wButtons;
		}
	} else if (v.menu) {
		if (pressed & XINPUT_GAMEPAD_DPAD_UP)
			v.menuRow = (v.menuRow + MENU_ROWS - 1) % MENU_ROWS;
		if (pressed & XINPUT_GAMEPAD_DPAD_DOWN)
			v.menuRow = (v.menuRow + 1) % MENU_ROWS;
		if (pressed & XINPUT_GAMEPAD_A) {
			if (v.menuRow == 1) {
				v.cursor = !v.cursor;
				v.cursorOnAt = Ms();
				v.keyboard = false;
				Log("Overlay: gamepad cursor %s", v.cursor ? "on" : "off");
			} else if (v.menuRow == 2) {
				v.keyboard = true;
				v.keyRow = 1;
				v.keyColumn = 0;
			} else if (v.menuRow == 3) {
				// Back to the games without ending the session: Continue playing resumes it, here or elsewhere
				Log("Overlay: leave the game running");
				g_leaveRunning = true;
				g_quitRequested = true;
			} else if (v.menuRow == 4) {
				v.confirmExit = true;
				v.confirmRow = 0;
			}
			v.menu = false;
			swallow = pad.wButtons;
		} else if (pressed & XINPUT_GAMEPAD_B) {
			v.menu = false;
			swallow = pad.wButtons;
		}
	} else if (v.keyboard) {
		if (pressed & XINPUT_GAMEPAD_DPAD_UP)
			v.keyRow = (v.keyRow + KEYBOARD_ROWS - 1) % KEYBOARD_ROWS;
		if (pressed & XINPUT_GAMEPAD_DPAD_DOWN)
			v.keyRow = (v.keyRow + 1) % KEYBOARD_ROWS;
		if (pressed & XINPUT_GAMEPAD_DPAD_LEFT)
			v.keyColumn = (v.keyColumn + KEYBOARD_COLUMNS - 1) % KEYBOARD_COLUMNS;
		if (pressed & XINPUT_GAMEPAD_DPAD_RIGHT)
			v.keyColumn = (v.keyColumn + 1) % KEYBOARD_COLUMNS;
		if (pressed & XINPUT_GAMEPAD_A)
			TypeKey(encoder, send, context, v);
		if (pressed & XINPUT_GAMEPAD_X)
			TapKey(encoder, send, context, SPECIAL_KEYS[BACKSPACE]);
		if (pressed & XINPUT_GAMEPAD_Y)
			TapKey(encoder, send, context, SPECIAL_KEYS[SPACE]);
		if (pressed & XINPUT_GAMEPAD_RIGHT_SHOULDER)
			TapKey(encoder, send, context, SPECIAL_KEYS[ENTER]);
		if (pressed & XINPUT_GAMEPAD_LEFT_SHOULDER)
			v.shift = !v.shift;
		if (pressed & XINPUT_GAMEPAD_B)
			v.keyboard = false;
		if (!v.keyboard)
			swallow = pad.wButtons;
	} else if (v.cursor) {
		MoveCursor(pad, v, seconds);
		int dx = (int)pendingX, dy = (int)pendingY;
		if (dx || dy) {
			pendingX -= dx;
			pendingY -= dy;
			Send(send, context, InputMouseMove(encoder, dx, dy));
		}
		WORD held = pad.wButtons & ~swallow;
		SetMouse(encoder, send, context, MOUSE_LEFT, (held & XINPUT_GAMEPAD_A) != 0);
		SetMouse(encoder, send, context, MOUSE_RIGHT, (held & XINPUT_GAMEPAD_B) != 0);
		SetMouse(encoder, send, context, MOUSE_MIDDLE, (held & XINPUT_GAMEPAD_X) != 0);
		for (int i = 0; i < 4; i++) {
			bool down = (held & ARROW_BUTTONS[i]) != 0;
			if (down != ((arrowsDown & ARROW_BUTTONS[i]) != 0)) {
				Send(send, context, InputKey(encoder, SPECIAL_KEYS[ARROW_KEYS[i]], down));
				arrowsDown ^= ARROW_BUTTONS[i];
			}
		}
		if (pressed & XINPUT_GAMEPAD_Y & ~swallow) {
			ReleaseAll(encoder, send, context);
			v.keyboard = true;
			v.keyRow = 1;
			v.keyColumn = 0;
			swallow = pad.wButtons;
		}
	}

	// The game's gamepad only gets the controller when nothing else has it, and not the buttons still held from a
	// menu choice
	memset(&toGame, 0, sizeof(toGame));
	if (!v.menu && !v.cursor && !v.keyboard && !v.confirmExit && wasGamepad) {
		toGame = pad;
		toGame.wButtons &= ~swallow;
	}

	EnterCriticalSection(&lock);
	view = v;
	LeaveCriticalSection(&lock);
}

OverlayView OverlayGetView() {
	OverlayView copy;
	memset(&copy, 0, sizeof(copy));
	if (!lockReady)
		return copy;
	EnterCriticalSection(&lock);
	copy = view;
	LeaveCriticalSection(&lock);
	return copy;
}

const char* OverlayKeyLabel(int row, int column, bool shift) {
	static char text[2];
	Special special = SpecialAt(row, column);
	if (special != NONE)
		return SPECIAL_LABELS[special];
	text[0] = (shift ? SHIFTED : CHARACTERS)[row][column];
	text[1] = 0;
	return text;
}

const char* OverlayMenuLabel(int row, const OverlayView& v) {
	(void)v;
	switch (row) {
	case 1: return "Mouse cursor";
	case 2: return "Keyboard";
	case 3: return "Leave game running";
	case 4: return "Exit game";
	default: return "Back to game";
	}
}
