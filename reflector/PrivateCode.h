#pragma once

// PrivateCode -- the codes of the private channels (private calls)
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <cstdint>
#include <string>

// Up to 26 private channels per reflector
constexpr int kMaxPrivate = 26;

// A private channel n (0-25) has the code 0xA0 + n where a module has its letter,
// and 0xC0 + n as the first byte of a standby connection (as a module's lower case letter).
// The codes are compared as unsigned: char may be signed.
inline char PrivateCode(int n) { return char(0xA0 + n); }
inline bool IsPrivateCode(char c) { return uint8_t(c) >= 0xA0 && uint8_t(c) < 0xA0 + kMaxPrivate; }
// the owner of a slot a text message goes over (SSlotOwner); no channel, IsPrivateCode is false.
// Messages all have the same one, SSlotOwner::pair tells them apart
constexpr char kPrivateData = char(0xA0 + kMaxPrivate);
// -1 for a code that is none
inline int PrivateIndex(char c) { return IsPrivateCode(c) ? int(uint8_t(c)) - 0xA0 : -1; }
inline char PrivateStandbyCode(char c) { return char(uint8_t(c) + 0x20); }
// 0xC0 + n becomes 0xA0 + n and true; anything else stays
inline bool FromPrivateStandby(char &c)
{
	if (uint8_t(c) >= 0xC0 && uint8_t(c) < 0xC0 + kMaxPrivate) {
		c = char(uint8_t(c) - 0x20);
		return true;
	}
	return false;
}
// "P1" to "P26"
inline std::string PrivateLabel(char c) { return "P" + std::to_string(PrivateIndex(c) + 1); }
// for the log: a module's letter, or "P1" to "P26"
inline std::string ModuleLabel(char c) { return IsPrivateCode(c) ? PrivateLabel(c) : std::string(1, c); }
