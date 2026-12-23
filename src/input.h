#pragma once
#if defined(XENONNOW_XSDK)
#include "../xsdk/platform_legacy_xsdk.h"
#else
#include "platform.h"
#endif
#include <string>

// GeForce NOW's input channel format (OpenNOW-vita's input_protocol.rs): controller state in XInput conventions,
// plus a heartbeat every 2 s.
struct InputEncoder {
	int version;            // the server's input protocol version, 3 adds a timestamp wrapper
	uint64_t startUs;
};

void InputInit(InputEncoder& encoder);
// Reads the server's first message on the input channel, returns false if it isn't the version handshake
bool InputHandshake(InputEncoder& encoder, const unsigned char* data, size_t length);
std::string InputHeartbeat(const InputEncoder& encoder);
std::string InputGamepad(const InputEncoder& encoder, int controller, unsigned int bitmap, const XINPUT_GAMEPAD& pad);

// Mouse and keyboard for the cloud PC's desktop. Movement is relative (the protocol has no absolute position).
enum MouseButton { MOUSE_LEFT = 1, MOUSE_MIDDLE = 2, MOUSE_RIGHT = 3 };
std::string InputMouseMove(const InputEncoder& encoder, int dx, int dy);
std::string InputMouseButton(const InputEncoder& encoder, MouseButton button, bool down);

// A Windows virtual key with its set 1 scancode; modifiers 1 is Shift
struct KeyStroke {
	unsigned int keycode, scancode, modifiers;
};
const unsigned int KEY_SHIFT = 0x01, KEY_CTRL = 0x02, KEY_ALT = 0x04;
std::string InputKey(const InputEncoder& encoder, const KeyStroke& key, bool down);
// The key that types an ASCII character on a US layout, false if there's none
bool InputKeyForChar(char character, KeyStroke& key);
