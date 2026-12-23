#include "json.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#if !defined(_MSC_VER)
#define _snprintf snprintf
#define _vsnprintf vsnprintf
#endif

namespace {

struct Parser {
	const char* p;
	const char* end;
	int depth;
};

void SkipSpace(Parser& s) {
	while (s.p < s.end && (*s.p == ' ' || *s.p == '\t' || *s.p == '\r' || *s.p == '\n'))
		s.p++;
}

void AppendUtf8(std::string& out, unsigned int code) {
	if (code < 0x80) {
		out += (char)code;
	} else if (code < 0x800) {
		out += (char)(0xC0 | (code >> 6));
		out += (char)(0x80 | (code & 0x3F));
	} else if (code < 0x10000) {
		out += (char)(0xE0 | (code >> 12));
		out += (char)(0x80 | ((code >> 6) & 0x3F));
		out += (char)(0x80 | (code & 0x3F));
	} else {
		out += (char)(0xF0 | (code >> 18));
		out += (char)(0x80 | ((code >> 12) & 0x3F));
		out += (char)(0x80 | ((code >> 6) & 0x3F));
		out += (char)(0x80 | (code & 0x3F));
	}
}

bool ParseHex4(Parser& s, unsigned int& value) {
	if (s.end - s.p < 4)
		return false;
	value = 0;
	for (int i = 0; i < 4; i++) {
		char c = *s.p++;
		value <<= 4;
		if (c >= '0' && c <= '9') value |= c - '0';
		else if (c >= 'a' && c <= 'f') value |= c - 'a' + 10;
		else if (c >= 'A' && c <= 'F') value |= c - 'A' + 10;
		else return false;
	}
	return true;
}

bool ParseString(Parser& s, std::string& out) {
	if (s.p >= s.end || *s.p != '"')
		return false;
	s.p++;
	while (s.p < s.end) {
		char c = *s.p++;
		if (c == '"')
			return true;
		if (c != '\\') {
			if ((unsigned char)c < 0x20)
				return false;
			out += c;
			continue;
		}
		if (s.p >= s.end)
			return false;
		c = *s.p++;
		switch (c) {
		case '"': out += '"'; break;
		case '\\': out += '\\'; break;
		case '/': out += '/'; break;
		case 'b': out += '\b'; break;
		case 'f': out += '\f'; break;
		case 'n': out += '\n'; break;
		case 'r': out += '\r'; break;
		case 't': out += '\t'; break;
		case 'u': {
			unsigned int code;
			if (!ParseHex4(s, code))
				return false;
			if (code >= 0xD800 && code <= 0xDBFF) {
				if (s.end - s.p < 6 || s.p[0] != '\\' || s.p[1] != 'u')
					return false;
				s.p += 2;
				unsigned int low;
				if (!ParseHex4(s, low) || low < 0xDC00 || low > 0xDFFF)
					return false;
				code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
			} else if (code >= 0xDC00 && code <= 0xDFFF) {
				return false;
			}
			AppendUtf8(out, code);
			break;
		}
		default:
			return false;
		}
	}
	return false;
}

Json* NewNode(JsonType type) {
	Json* node = new Json;
	node->type = type;
	node->number = 0;
	node->child = nullptr;
	node->next = nullptr;
	return node;
}

Json* ParseValue(Parser& s);

Json* ParseContainer(Parser& s, bool object) {
	Json* node = NewNode(object ? JSON_OBJECT : JSON_ARRAY);
	Json** tail = &node->child;
	s.p++;
	SkipSpace(s);
	if (s.p < s.end && *s.p == (object ? '}' : ']')) {
		s.p++;
		return node;
	}
	while (s.p < s.end) {
		std::string key;
		if (object) {
			SkipSpace(s);
			if (!ParseString(s, key))
				break;
			SkipSpace(s);
			if (s.p >= s.end || *s.p != ':')
				break;
			s.p++;
		}
		Json* value = ParseValue(s);
		if (!value)
			break;
		value->key = key;
		*tail = value;
		tail = &value->next;
		SkipSpace(s);
		if (s.p < s.end && *s.p == ',') {
			s.p++;
			continue;
		}
		if (s.p < s.end && *s.p == (object ? '}' : ']')) {
			s.p++;
			return node;
		}
		break;
	}
	JsonFree(node);
	return nullptr;
}

Json* ParseValue(Parser& s) {
	SkipSpace(s);
	if (s.p >= s.end || ++s.depth > 64)
		return nullptr;
	Json* node = nullptr;
	char c = *s.p;
	if (c == '{' || c == '[') {
		node = ParseContainer(s, c == '{');
	} else if (c == '"') {
		node = NewNode(JSON_STRING);
		if (!ParseString(s, node->text)) {
			JsonFree(node);
			node = nullptr;
		}
	} else if (c == 't' && s.end - s.p >= 4 && !strncmp(s.p, "true", 4)) {
		node = NewNode(JSON_BOOL);
		node->number = 1;
		s.p += 4;
	} else if (c == 'f' && s.end - s.p >= 5 && !strncmp(s.p, "false", 5)) {
		node = NewNode(JSON_BOOL);
		s.p += 5;
	} else if (c == 'n' && s.end - s.p >= 4 && !strncmp(s.p, "null", 4)) {
		node = NewNode(JSON_NULL);
		s.p += 4;
	} else if (c == '-' || (c >= '0' && c <= '9')) {
		const char* start = s.p;
		bool valid = true;
		if (*s.p == '-')
			s.p++;
		if (s.p >= s.end) {
			valid = false;
		} else if (*s.p == '0') {
			s.p++;
			if (s.p < s.end && *s.p >= '0' && *s.p <= '9')
				valid = false;
		} else if (*s.p >= '1' && *s.p <= '9') {
			do { s.p++; } while (s.p < s.end && *s.p >= '0' && *s.p <= '9');
		} else {
			valid = false;
		}
		if (valid && s.p < s.end && *s.p == '.') {
			s.p++;
			if (s.p >= s.end || *s.p < '0' || *s.p > '9') {
				valid = false;
			} else {
				do { s.p++; } while (s.p < s.end && *s.p >= '0' && *s.p <= '9');
			}
		}
		if (valid && s.p < s.end && (*s.p == 'e' || *s.p == 'E')) {
			s.p++;
			if (s.p < s.end && (*s.p == '+' || *s.p == '-'))
				s.p++;
			if (s.p >= s.end || *s.p < '0' || *s.p > '9') {
				valid = false;
			} else {
				do { s.p++; } while (s.p < s.end && *s.p >= '0' && *s.p <= '9');
			}
		}
		if (valid) {
			const std::string numberText(start, static_cast<size_t>(s.p - start));
			char* parsedEnd = nullptr;
			const double number = strtod(numberText.c_str(), &parsedEnd);
			if (!parsedEnd || *parsedEnd || !std::isfinite(number)) {
				valid = false;
			} else {
				node = NewNode(JSON_NUMBER);
				node->number = number;
			}
		}
	}
	s.depth--;
	return node;
}

}  // namespace

Json* JsonParse(const std::string& text) {
	Parser s;
	s.p = text.c_str();
	s.end = s.p + text.size();
	s.depth = 0;
	Json* result = ParseValue(s);
	SkipSpace(s);
	if (!result || s.p != s.end) {
		JsonFree(result);
		return nullptr;
	}
	return result;
}

void JsonFree(Json* json) {
	while (json) {
		Json* next = json->next;
		JsonFree(json->child);
		delete json;
		json = next;
	}
}

Json* JsonGet(const Json* object, const char* key) {
	if (!object || object->type != JSON_OBJECT)
		return nullptr;
	for (Json* member = object->child; member; member = member->next)
		if (member->key == key)
			return member;
	return nullptr;
}

std::string JsonString(const Json* object, const char* key, const char* fallback) {
	Json* member = JsonGet(object, key);
	if (member && member->type == JSON_STRING)
		return member->text;
	if (member && member->type == JSON_NUMBER) {
		char buffer[32];
		double n = member->number;
		if (n == (double)(long long)n)
			_snprintf(buffer, sizeof(buffer), "%lld", (long long)n);
		else
			_snprintf(buffer, sizeof(buffer), "%g", n);
		buffer[sizeof(buffer) - 1] = 0;
		return buffer;
	}
	return fallback;
}

double JsonNumber(const Json* object, const char* key, double fallback) {
	Json* member = JsonGet(object, key);
	if (member && (member->type == JSON_NUMBER || member->type == JSON_BOOL))
		return member->number;
	if (member && member->type == JSON_STRING)
		return strtod(member->text.c_str(), nullptr);
	return fallback;
}

std::string JsonQuote(const std::string& text) {
	std::string out = "\"";
	for (size_t i = 0; i < text.size(); i++) {
		unsigned char c = (unsigned char)text[i];
		if (c == '"') out += "\\\"";
		else if (c == '\\') out += "\\\\";
		else if (c == '\n') out += "\\n";
		else if (c == '\r') out += "\\r";
		else if (c == '\t') out += "\\t";
		else if (c < 0x20) {
			char buffer[8];
			_snprintf(buffer, sizeof(buffer), "\\u%04x", c);
			buffer[7] = 0;
			out += buffer;
		} else out += (char)c;
	}
	return out + "\"";
}
