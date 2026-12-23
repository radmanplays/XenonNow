// The NVST input channel's binary format, following OpenNOW-vita (MPL-2.0, src/gfn/input_protocol.rs). Packet types
// and payload fields are little-endian, the v3 wrapper is big-endian; the console is big-endian, so every field is
// written byte by byte.
#include "input.h"
#if defined(XENONNOW_XSDK)
#include "../xsdk/platform_xsdk.h"
#endif

namespace {

const uint32_t INPUT_HEARTBEAT = 2;
const uint32_t INPUT_GAMEPAD_EVENT_CODE = 12;
const uint32_t INPUT_KEY_DOWN = 3;
const uint32_t INPUT_KEY_UP = 4;
const uint32_t INPUT_MOUSE_MOVE_REL = 7;
const uint32_t INPUT_MOUSE_BUTTON_DOWN = 8;
const uint32_t INPUT_MOUSE_BUTTON_UP = 9;
const int MAX_MOUSE_DELTA = 4096;
const unsigned char WRAPPER_LEGACY_INPUT = 0x21;
const unsigned char WRAPPER_SINGLE_INPUT = 0x22;
const unsigned char WRAPPER_VERSION_MARKER = 0x23;
const unsigned int GAMEPAD_PAYLOAD_SIZE = 26;
const unsigned int GAMEPAD_INNER_SIZE = 20;
const unsigned int GAMEPAD_RESERVED_MARKER = 85;

uint64_t NowUs() {
#if defined(XENONNOW_XSDK)
	return XenonNowXsdk::MonotonicMicroseconds();
#else
	static LARGE_INTEGER frequency;
	if (!frequency.QuadPart)
		QueryPerformanceFrequency(&frequency);
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	return (uint64_t)(now.QuadPart / frequency.QuadPart) * 1000000 +
		(uint64_t)(now.QuadPart % frequency.QuadPart) * 1000000 / frequency.QuadPart;
#endif
}

void Le16(std::string& out, unsigned int v) {
	out += (char)(v & 0xFF);
	out += (char)((v >> 8) & 0xFF);
}

void Le32(std::string& out, uint32_t v) {
	for (int i = 0; i < 4; i++)
		out += (char)((v >> (8 * i)) & 0xFF);
}

void Le64(std::string& out, uint64_t v) {
	for (int i = 0; i < 8; i++)
		out += (char)((v >> (8 * i)) & 0xFF);
}

void Be16(std::string& out, unsigned int v) {
	out += (char)((v >> 8) & 0xFF);
	out += (char)(v & 0xFF);
}

void Be64(std::string& out, uint64_t v) {
	for (int i = 7; i >= 0; i--)
		out += (char)((v >> (8 * i)) & 0xFF);
}

void Be32(std::string& out, uint32_t v) {
	for (int i = 3; i >= 0; i--)
		out += (char)((v >> (8 * i)) & 0xFF);
}

// v3: [0x23][u64 BE timestamp][0x22][payload], v2: the bare payload. A single event has no length.
std::string WrapSingle(const InputEncoder& encoder, uint64_t timestamp, const std::string& payload) {
	if (encoder.version < 3)
		return payload;
	std::string out(1, (char)WRAPPER_VERSION_MARKER);
	Be64(out, timestamp);
	out += (char)WRAPPER_SINGLE_INPUT;
	return out + payload;
}

// Set 1 scancodes of a-z and of the number row 1-9, 0
const unsigned char LETTER_SCANCODES[26] = {
	0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
	0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C,
};
const unsigned char DIGIT_SCANCODES[10] = { 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B };

struct Punctuation {
	char plain, shifted;
	unsigned char keycode, scancode;
};
const Punctuation PUNCTUATION[] = {
	{ '-', '_', 0xBD, 0x0C }, { '=', '+', 0xBB, 0x0D }, { '[', '{', 0xDB, 0x1A }, { ']', '}', 0xDD, 0x1B },
	{ '\\', '|', 0xDC, 0x2B }, { ';', ':', 0xBA, 0x27 }, { '\'', '"', 0xDE, 0x28 }, { '`', '~', 0xC0, 0x29 },
	{ ',', '<', 0xBC, 0x33 }, { '.', '>', 0xBE, 0x34 }, { '/', '?', 0xBF, 0x35 },
};
const char SHIFTED_DIGITS[] = ")!@#$%^&*(";

// v3: [0x23][u64 BE timestamp][0x21][u16 BE length][payload], v2: the bare payload
std::string WrapLegacy(const InputEncoder& encoder, uint64_t timestamp, const std::string& payload) {
	if (encoder.version < 3)
		return payload;
	std::string out(1, (char)WRAPPER_VERSION_MARKER);
	Be64(out, timestamp);
	out += (char)WRAPPER_LEGACY_INPUT;
	Be16(out, (unsigned int)payload.size());
	return out + payload;
}

}  // namespace

void InputInit(InputEncoder& encoder) {
	encoder.version = 2;
	encoder.startUs = NowUs();
}

// Either [526 u16 LE][version u16 LE], or a leading 0x0e byte with the version in the first word
bool InputHandshake(InputEncoder& encoder, const unsigned char* data, size_t length) {
	if (length < 2)
		return false;
	unsigned int first = data[0] | (data[1] << 8);
	if (first == 526) {
		encoder.version = length >= 4 ? (data[2] | (data[3] << 8)) : 2;
		return true;
	}
	if (data[0] == 0x0e) {
		encoder.version = first;
		return true;
	}
	return false;
}

std::string InputHeartbeat(const InputEncoder&) {
	std::string out;
	Le32(out, INPUT_HEARTBEAT);
	return out;
}

std::string InputGamepad(const InputEncoder& encoder, int controller, unsigned int bitmap, const XINPUT_GAMEPAD& pad) {
	uint64_t timestamp = NowUs() - encoder.startUs;
	std::string payload;
	Le32(payload, INPUT_GAMEPAD_EVENT_CODE);
	Le16(payload, GAMEPAD_PAYLOAD_SIZE);
	Le16(payload, (unsigned int)controller);
	Le16(payload, bitmap);
	Le16(payload, GAMEPAD_INNER_SIZE);
	Le16(payload, pad.wButtons);
	Le16(payload, pad.bLeftTrigger | (pad.bRightTrigger << 8));
	Le16(payload, (uint16_t)pad.sThumbLX);
	Le16(payload, (uint16_t)pad.sThumbLY);
	Le16(payload, (uint16_t)pad.sThumbRX);
	Le16(payload, (uint16_t)pad.sThumbRY);
	Le16(payload, 0);
	Le16(payload, GAMEPAD_RESERVED_MARKER);
	Le16(payload, 0);
	Le64(payload, timestamp);
	return WrapLegacy(encoder, timestamp, payload);
}

std::string InputMouseMove(const InputEncoder& encoder, int dx, int dy) {
	uint64_t timestamp = NowUs() - encoder.startUs;
	dx = dx < -MAX_MOUSE_DELTA ? -MAX_MOUSE_DELTA : dx > MAX_MOUSE_DELTA ? MAX_MOUSE_DELTA : dx;
	dy = dy < -MAX_MOUSE_DELTA ? -MAX_MOUSE_DELTA : dy > MAX_MOUSE_DELTA ? MAX_MOUSE_DELTA : dy;
	// The type is little-endian, the fields after it big-endian
	std::string payload;
	Le32(payload, INPUT_MOUSE_MOVE_REL);
	Be16(payload, (uint16_t)dx);
	Be16(payload, (uint16_t)dy);
	Be16(payload, 0);
	Be32(payload, 0);
	Be64(payload, timestamp);
	return WrapLegacy(encoder, timestamp, payload);
}

std::string InputMouseButton(const InputEncoder& encoder, MouseButton button, bool down) {
	uint64_t timestamp = NowUs() - encoder.startUs;
	std::string payload;
	Le32(payload, down ? INPUT_MOUSE_BUTTON_DOWN : INPUT_MOUSE_BUTTON_UP);
	payload += (char)button;
	payload += (char)0;
	Be32(payload, 0);
	Be64(payload, timestamp);
	return WrapSingle(encoder, timestamp, payload);
}

std::string InputKey(const InputEncoder& encoder, const KeyStroke& key, bool down) {
	uint64_t timestamp = NowUs() - encoder.startUs;
	std::string payload;
	Le32(payload, down ? INPUT_KEY_DOWN : INPUT_KEY_UP);
	Be16(payload, key.keycode);
	Be16(payload, key.modifiers);
	Be16(payload, key.scancode);
	Be64(payload, timestamp);
	return WrapSingle(encoder, timestamp, payload);
}

bool InputKeyForChar(char c, KeyStroke& key) {
	key.modifiers = 0;
	if (c == ' ') {
		key.keycode = 0x20;
		key.scancode = 0x39;
		return true;
	}
	if (c >= '0' && c <= '9') {
		key.keycode = (unsigned char)c;
		key.scancode = DIGIT_SCANCODES[c == '0' ? 9 : c - '1'];
		return true;
	}
	if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
		bool upper = c <= 'Z';
		int index = upper ? c - 'A' : c - 'a';
		key.keycode = 'A' + index;    // the virtual key is the capital letter, Shift gives the case
		key.scancode = LETTER_SCANCODES[index];
		key.modifiers = upper ? KEY_SHIFT : 0;
		return true;
	}
	for (int digit = 0; digit < 10; digit++)
		if (SHIFTED_DIGITS[digit] == c) {
			InputKeyForChar((char)('0' + digit), key);
			key.modifiers = KEY_SHIFT;
			return true;
		}
	for (size_t i = 0; i < sizeof(PUNCTUATION) / sizeof(PUNCTUATION[0]); i++)
		if (PUNCTUATION[i].plain == c || PUNCTUATION[i].shifted == c) {
			key.keycode = PUNCTUATION[i].keycode;
			key.scancode = PUNCTUATION[i].scancode;
			key.modifiers = PUNCTUATION[i].shifted == c ? KEY_SHIFT : 0;
			return true;
		}
	return false;
}
