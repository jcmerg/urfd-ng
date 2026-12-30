#pragma once

// DmrExchange -- text messages between a DMR radio and one station of another protocol
//
// Sends the station's texts to the radio, each packet up to three times, and answers the radio's
// own with what it waits for. Pure logic: no lock, no globals, the time is passed in. The caller
// sends the bursts, when the radio is quiet, and delivers what the radio wrote. In place of a text
// it also sends the messages of Motorola's location service (DmrLocation.h).
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "DmrData.h"
#include "DmrText.h"

using DmrClock = std::chrono::steady_clock;

constexpr std::chrono::milliseconds kDmrBurstTime { 60 };	// a timeslot comes round again
// MMDVMHost makes 15 preambles of the one it gets: so much longer a packet is on the air
constexpr std::chrono::milliseconds kDmrPreambleTime { 14 * 60 };
constexpr unsigned kDmrTries = 3;							// of a packet the radio does not confirm
constexpr std::chrono::seconds kDmrRetryTime { 5 };			// from the end of one to the next
// The acknowledgement of a text, TMS or Hytera's, is one of the text service, besides the response
constexpr std::chrono::seconds kDmrTextAckTime { 5 };		// the radio's comes after its response
constexpr std::chrono::milliseconds kDmrAckGap { 1500 };	// quiet after a response, a radio does not take what comes sooner
constexpr std::chrono::seconds kDmrRepeatTime { 30 };		// the same text again is a repeat

// what a packet of the radio was
enum class EDmrGot
{
	nothing,	// a response or an acknowledgement
	text,		// to be delivered, then Accept()
	repeat,		// of a text that was delivered; acknowledged again
	damaged,	// the radio was asked for it again, if it waits for a response
	unknown		// no text that can be read; not acknowledged, as is a text without Accept()
};

// how a text to the radio ended
enum class EDmrEnd { confirmed, unconfirmed, refused };

class CDmrExchange
{
public:
	// number: of the first packet to the radio, any
	CDmrExchange(uint32_t radio, uint32_t station, uint16_t number) : m_Radio(radio), m_Station(station), m_Number(number), m_Ns(uint8_t(number)) {}

	// a text for the radio, not while there is one: in parts of kDmrTextUnits, one after another.
	// False: it has none
	bool Send(const SDmrFormat &format, const std::string &utf8, DmrClock::time_point now);
	// a datagram in its place, as one part; TextEnd() has how it ended as well
	void SendData(uint16_t port, const std::vector<uint8_t> &data, DmrClock::time_point now);
	bool HasText(void) const { return EStep::none != m_Step; }
	// it has no end yet; HasText() also while the acknowledgement of one that ended is waited for
	bool IsUnderWay(void) const { return HasText() && !m_Parts.empty(); }
	// nothing is to be sent before the radio answers or the time for that is over
	bool IsWaiting(void) const { return (EStep::sent == m_Step || EStep::confirmed == m_Step) && m_Bursts.empty() && m_Response.empty() && !m_TextAck; }
	// a try of the text is next, nothing is under way
	bool IsDue(void) const { return EStep::due == m_Step && m_Bursts.empty() && m_Response.empty() && !m_TextAck; }
	// how it ended, once
	std::optional<EDmrEnd> TextEnd(DmrClock::time_point now);
	// the part it is at or ended with, from 1, and how many it has
	size_t Part(void) const { return m_PartIndex; }
	size_t Parts(void) const { return m_PartCount; }

	// a packet of the radio, whole or not (a pause ends one whose last block is lost)
	EDmrGot Received(const CDmrDataAssembler &packet, DmrClock::time_point now);
	const SDmrText &Text(void) const { return m_Text; }		// what it said
	EDmrTextFormat TextFormat(void) const { return m_TextFormat; }
	// the text received last was handed over: now the radio gets its response and acknowledgement
	void Accept(DmrClock::time_point now);
	// what was received last is no text but was taken: the radio gets its response
	void Acknowledge(void);

	// nothing more goes out; the text to the radio is gone without a TextEnd()
	void Stop(void);

	// something goes out or is waited for
	bool IsBusy(void) const { return HasText() || !m_Bursts.empty() || !m_Response.empty() || m_TextAck; }
	// the next burst if one is due, never two within kDmrBurstTime. first: of its packet
	bool NextBurst(DmrClock::time_point now, SDmrBurst &burst, bool &first);
	// it is busy, or the radio's response to the last text acknowledgement may still come
	bool IsListening(DmrClock::time_point now) const { return IsBusy() || now < m_TextAckEnd; }
	// before this none is due
	DmrClock::time_point NextTime(void) const { return m_NextBurst; }
	// nothing to remember either
	bool IsOver(DmrClock::time_point now) const { return !IsBusy() && (m_Delivered.empty() || now - m_Delivered.back().second >= kDmrRepeatTime); }

private:
	// of the text's present part: to be sent, on its way out, sent, confirmed but for the text acknowledgement
	enum class EStep { none, due, sending, sent, confirmed };

	void NextPart(DmrClock::time_point now);
	void Begin(DmrClock::time_point now);
	void Check(DmrClock::time_point now);
	void Confirmed(bool byText, DmrClock::time_point now);
	void End(EDmrEnd end);
	void Answer(DmrClock::time_point now);
	void Load(const SDmrMessage &msg);

	uint32_t m_Radio, m_Station;
	uint16_t m_Number;	// of the next text or acknowledgement
	uint8_t m_Ns;		// of the next packet

	// the text to the radio
	EStep m_Step = EStep::none;
	SDmrFormat m_Format;
	std::deque<std::string> m_Parts;	// the first is the present one
	size_t m_PartIndex = 0, m_PartCount = 0;
	SDmrMessage m_Part;
	uint16_t m_PartNumber = 0;		// as the acknowledgement has it
	uint8_t m_PartNs = 0;			// a bit for each N(S) it was sent with
	unsigned m_Tries = 0;
	DmrClock::time_point m_StepEnd;	// sent, confirmed: no longer than this
	std::optional<EDmrEnd> m_End;

	// from the radio
	SDmrMessage m_Received;
	SDmrText m_Text;
	EDmrTextFormat m_TextFormat = EDmrTextFormat::unknown;
	std::deque<std::pair<std::string, DmrClock::time_point>> m_Delivered;

	// going out: the present packet, and what comes next
	std::deque<SDmrBurst> m_Bursts;
	bool m_First = false, m_IsPart = false;	// of the present one: nothing went out yet; it is the text's
	bool m_IsTextAck = false;		// or the text acknowledgement
	DmrClock::time_point m_TextAckEnd;	// IsListening
	std::vector<SDmrBurst> m_Response;
	std::optional<SDmrMessage> m_TextAck;
	DmrClock::time_point m_NextBurst;
	DmrClock::time_point m_Quiet;	// nothing but a response before this
};
