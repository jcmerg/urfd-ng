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
	motorola,	// Motorola's text message service (TMS), UDP port 4007
	hytera		// Hytera's HDAP, whatever the UDP port
};

// what a radio reads
struct SDmrFormat
{
	EDmrTextFormat format = EDmrTextFormat::unknown;
	uint16_t radioPort = 0, port = 0;	// hytera: the UDP ports its text came from and went to

	SDmrFormat(EDmrTextFormat f = EDmrTextFormat::unknown, uint16_t from = 0, uint16_t to = 0) : format(f), radioPort(from), port(to) {}
	operator EDmrTextFormat() const { return format; }
};

// Motorola's location service (DmrLocation.h): a radio's registration, and the positions
constexpr uint16_t kDmrRegistrationPort = 4005, kDmrPositionPort = 4001;

// the UDP datagram in a packet; a port is 0 when it is not known
struct SDmrDatagram
{
	uint16_t from = 0, to = 0;
	std::vector<uint8_t> data;
};
bool DecodeDmrDatagram(const SDmrMessage &msg, SDmrDatagram &datagram);
// from the network to a radio, the same port on both sides
void EncodeDmrDatagram(uint32_t src, uint32_t dst, uint16_t port, uint16_t number, const std::vector<uint8_t> &data, SDmrMessage &msg);

// "motorola", as the log and [Private] have it
const char *DmrFormatName(EDmrTextFormat format);

// the longest text sent, in UTF-16 units (an emoji has two)
constexpr size_t kDmrTextUnits = 140;

struct SDmrText
{
	std::string utf8;		// may be empty
	// Motorola and Hytera
	bool isAck = false;		// no text, but the acknowledgement of text number
	bool wantsAck = false;	// the sender waits for EncodeTextAck's besides the response
	uint32_t number = 0;	// Motorola: 0 to 127; a text sent again may have another
	// the UDP ports it came from and went to, 0: none or not known; also of an unknown format
	uint16_t radioPort = 0, port = 0;
};

// The text of a complete message, or a radio's acknowledgement of one
EDmrTextFormat DecodeDmrText(const SDmrMessage &msg, SDmrText &text);

// What a packet is, for the log: "text", "position" and "registration" (Motorola's location service
// and its registration), "response", "damaged" (blocks are missing or a CRC is wrong), else "data"
const char *DmrKind(const CDmrDataAssembler &packet);

// A text as a confirmed packet. number is the sender's running number: that of the text
// (Motorola: its low 7 bits), the IP packet's, and msg.ns. To send it again take the next msg.ns alone.
// False: format unknown, no text, or longer than kDmrTextUnits
// group: to the talkgroup dst, unconfirmed
bool EncodeDmrText(const SDmrFormat &format, const std::string &utf8, uint32_t src, uint32_t dst, uint16_t number, SDmrMessage &msg, bool group = false);

// A text in parts of at most units UTF-16 units each, together the whole text. Cut behind a
// space in the second half of a part if there is one, never within a character
std::vector<std::string> SplitDmrText(const std::string &utf8, size_t units);

// The acknowledgement of a received text that wants one, for its sender, in its format. It goes out
// some 1.5 s after the response (EncodeDmrResponse); number as above, of the one who acknowledges
void EncodeTextAck(EDmrTextFormat format, const SDmrMessage &received, const SDmrText &text, uint16_t number, SDmrMessage &msg);
