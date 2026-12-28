#pragma once

// StationTable -- where a station is, for private calls and messages
//
// The place a station was heard last, the conversations that go back the way they came and
// keep their channel, and the format a DMR radio writes texts in. Pure logic: no lock (the caller holds one), no globals, the time is passed in.
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "DmrText.h"

using PrivateClock = std::chrono::steady_clock;

// who: a DMR ID (without the hotspot suffix) or an M17 callsign with its suffix but
// no module ("N0CALL-P", CPrivateCalls::StationName), one of them set
struct SStationId
{
	uint32_t dmrid = 0;
	std::string callsign;
	bool operator==(const SStationId &o) const { return dmrid == o.dmrid && callsign == o.callsign; }
};

// where: the client object's id (CClient::GetId), its slot (0: no slots) and whether it is a link
struct SStationPlace
{
	uint32_t client = 0;
	uint8_t slot = 0;
	bool link = false;
	bool operator==(const SStationPlace &o) const { return client == o.client && slot == o.slot; }
};

class CStationTable
{
public:
	// LocationTimeout and ReplyTimeout in minutes; a ReplyTimeout of 0 switches conversations off
	void SetTimeouts(unsigned locationMin, unsigned replyMin);
	// a station was heard: a link never replaces a local entry that is still valid
	void Heard(const SStationId &, const SStationPlace &, PrivateClock::time_point now);
	// a call or message from one station reached the other: they answer each other the
	// way it went. The way to a station holds until ReplyTimeout after its own last
	// transmission to the other (at first: after the other's), so that one who calls
	// again and again finds it where it is heard by then
	void Reached(const SStationId &from, const SStationPlace &, const SStationId &to, const SStationPlace &, PrivateClock::time_point now);
	// and that call ended: the time for the answer begins
	void Ended(const SStationId &from, const SStationPlace &, const SStationId &to, const SStationPlace &, PrivateClock::time_point now);
	// where "to" is for a transmission from "from": a conversation first, then the table;
	// links: also where a link heard it, without a conversation
	std::optional<SStationPlace> Find(const SStationId &from, const SStationId &to, PrivateClock::time_point now, bool links = true) const;
	// the DMR IDs heard and still valid, the one heard last first; client: only those there, 0: all
	std::vector<uint32_t> HeardIds(uint32_t client, PrivateClock::time_point now) const;
	// the format a radio reads: the one set for it, else that of its own last text, else motorola
	// for one that registered with Motorola's location service; unknown without any of these.
	// Only those set are kept beyond the last kMaxFormats
	void SetFormats(const std::map<uint32_t, EDmrTextFormat> &formats) { m_SetFormat = formats; }
	void Wrote(uint32_t dmrid, EDmrTextFormat);
	void Registered(uint32_t dmrid);
	EDmrTextFormat TextFormat(uint32_t dmrid) const;
	static constexpr size_t kMaxFormats = 10000;
	// the private channel of the first call between two stations (SPrivateRoute::pair), until
	// ReplyTimeout after the last transmission of the two; a call that had another one does not
	// change it. channel -1: a message, which has none and keeps the one of the calls
	void KeepChannel(uint64_t pair, int channel, const SStationPlace &, const SStationPlace &, PrivateClock::time_point now);
	// -1: none
	int Channel(uint64_t pair, PrivateClock::time_point now) const;
	bool IsKept(int channel, PrivateClock::time_point now) const;
	// where everybody is and who talks to whom, not the formats
	void Forget(void);
	// a client disconnected: its entries and its conversations end
	void ClientGone(uint32_t client);
	void Purge(PrivateClock::time_point now);

private:
	struct SEntry
	{
		SStationPlace place;
		PrivateClock::time_point time;
	};
	struct SConversation
	{
		SStationPlace place;	// of the one that is called
		uint32_t clients[2];	// of both
		PrivateClock::time_point time;
	};
	struct SChannel
	{
		int channel;
		uint32_t clients[2];	// of both
		PrivateClock::time_point time;
	};
	struct SFormat
	{
		EDmrTextFormat format;
		bool wrote;		// false: it only registered
		uint64_t order;	// the lowest is the oldest
	};
	void SetFormat(uint32_t dmrid, EDmrTextFormat, bool wrote);
	static std::string Key(const SStationId &);
	static std::string Key(const SStationId &from, const SStationId &to) { return Key(from) + '>' + Key(to); }
	bool Valid(const SEntry &e, PrivateClock::time_point now) const { return now - e.time < m_LocationTimeout; }
	bool Valid(const SConversation &c, PrivateClock::time_point now) const { return now - c.time < m_ReplyTimeout; }
	bool Valid(const SChannel &c, PrivateClock::time_point now) const { return now - c.time < m_ReplyTimeout; }

	std::chrono::minutes m_LocationTimeout{1440};
	std::chrono::minutes m_ReplyTimeout{10};
	std::map<std::string, SEntry> m_Location;
	std::map<std::string, SConversation> m_Conversation;
	std::map<uint64_t, SChannel> m_Channel;
	std::map<uint32_t, SFormat> m_Format;
	uint64_t m_FormatOrder = 0;
	std::map<uint32_t, EDmrTextFormat> m_SetFormat;
};

// a private stream as the choice of one for a new call sees it
struct SPoolEntry
{
	bool open;
	bool transcoder;	// a tcd is connected for it that has the vocoders the call needs
	bool kept;		// a running conversation has it (CStationTable::IsKept)
	PrivateClock::time_point closed;	// its last call
};
// the private stream for a new call, -1 for none: one with a transcoder, else, when
// both sides have the same codec, any; of those the conversation's own (-1: it has none), else
// the first that no other conversation has, else the one closed longest ago
int PickPrivateStream(const std::vector<SPoolEntry> &pool, bool sameCodec, int own);
