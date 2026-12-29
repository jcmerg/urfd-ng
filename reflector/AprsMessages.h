#pragma once

// AprsMessages -- text messages between the radios at a number of [APRS] and stations on APRS:
// what goes out, again until it is acknowledged, and what comes in, once. No I/O, no globals
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later

#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

constexpr size_t kAprsMessage = 67;	// the text of one message
constexpr size_t kAprsMessageParts = 3;	// a longer text goes in so many

class CAprsMessages
{
public:
	// first: where the message numbers begin, another one after each start
	explicit CAprsMessages(unsigned first = 0) : m_Number(first % 99999) {}

	// The radio is at this protocol and may get messages for source ("N0CALL-7"); again within kHere
	void Here(const void *where, uint32_t id, const std::string &source, int64_t now);
	void Gone(const void *where, uint32_t id);
	// nothing it wrote goes out any more
	void Cancel(uint32_t id);

	// "N0CALL-9 Hello": nullopt, it names no station; empty: it goes out; else why it does not.
	// source empty: the radio is off for APRS
	std::optional<std::string> Send(uint32_t id, const std::string &source, const std::string &text, int64_t now);

	// a line of the server
	void Line(const std::string &line, int64_t now);
	// the packets that are due
	std::vector<std::string> Due(int64_t now);
	// the stations the server is to send messages for, "g/N0CALL-7/...", empty: none
	std::string Filter(int64_t now);

	struct SText
	{
		uint64_t key;
		std::string from, text;
	};
	// The next one for the radio, then Done with whether it has it: only then it is acknowledged.
	// Not confirmed, it comes again a little later. Two radios of one callsign and SSID both get it,
	// the first that has it is enough
	std::optional<SText> Take(const void *where, uint32_t id, int64_t now);
	void Done(uint64_t key, bool confirmed, int64_t now);
	void Clear(void);

private:
	using Radio = std::pair<const void *, uint32_t>;
	struct SHere
	{
		std::string source;
		int64_t heard;
	};
	struct SOut
	{
		uint32_t id;
		std::string from, to, number, packet;
		unsigned tries;
		int64_t next;
	};
	struct SIn
	{
		enum EState { waiting, taken, done };
		uint64_t key, message;	// message: the same for every radio that gets it
		Radio radio;
		std::string from, to, number, text;
		EState state;
		int64_t came;
		int64_t next = 0;	// not before
		unsigned tries = 0;
	};
	void Acknowledge(const SIn &);
	// local: from a radio here, nobody sends it again. false: too many wait
	bool Receive(const std::string &from, const std::string &to, const std::string &number, const std::string &text, int64_t now, bool local = false);
	std::vector<Radio> Find(const std::string &source, int64_t now) const;

	std::mutex m_Mutex;
	std::map<Radio, SHere> m_Here;
	std::deque<SOut> m_Out;
	std::deque<SIn> m_In;
	std::vector<std::string> m_Acks;
	unsigned m_Number;
	uint64_t m_Key = 0;
};
