#pragma once

// DmrText -- the text messages in DMR packet data
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "DmrData.h"

enum class EDmrTextFormat
{
	unknown,
	standard,	// ETSI: UDP port 5016 (TS 102 361-3), or defined short data (TS 102 361-1)
	motorola	// Motorola's text message service (TMS), UDP port 4007
};

// of a radio's registration with Motorola's location service
constexpr uint16_t kDmrRegistrationPort = 4005;

// "motorola", as [Private] and the log have it
const char *DmrFormatName(EDmrTextFormat format);

// the longest text sent, in UTF-16 units (an emoji has two)
constexpr size_t kDmrTextUnits = 140;

struct SDmrText
{
	std::string utf8;		// may be empty
	bool isAck = false;		// Motorola: no text, but the acknowledgement of text number
	bool wantsAck = false;	// Motorola: the sender waits for EncodeTmsAck's besides the response
	uint8_t number = 0;		// Motorola: 0 to 127; a text sent again may have another
	uint16_t port = 0;		// the UDP port it went to, 0: none or not known; also of an unknown format
};

// The text of a complete message, or Motorola's acknowledgement of one
EDmrTextFormat DecodeDmrText(const SDmrMessage &msg, SDmrText &text);

// What a packet is, for the log: "text", "position" and "registration" (Motorola's location service
// and its registration), "response", "damaged" (blocks are missing or a CRC is wrong), else "data"
const char *DmrKind(const CDmrDataAssembler &packet);

// A text as a confirmed packet. number is the sender's running number: Motorola's text number
// (its low 7 bits), the IP packet's, and msg.ns. To send it again take the next msg.ns alone.
// False: format unknown, no text, or longer than kDmrTextUnits
bool EncodeDmrText(EDmrTextFormat format, const std::string &utf8, uint32_t src, uint32_t dst, uint16_t number, SDmrMessage &msg);

// A text in parts of at most units UTF-16 units each, together the whole text. Cut behind a
// space in the second half of a part if there is one, never within a character
std::vector<std::string> SplitDmrText(const std::string &utf8, size_t units);

// Motorola's acknowledgement of a received text, for its sender. It goes out some 1.5 s after
// the response (EncodeDmrResponse); number as above, of the one who acknowledges
void EncodeTmsAck(const SDmrMessage &received, const SDmrText &text, uint16_t number, SDmrMessage &msg);
