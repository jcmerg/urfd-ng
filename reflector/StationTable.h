#pragma once

// StationTable -- where a station is, for private calls and messages
//
// The place a station was heard last, and the conversations that go back the way
// they came. Pure logic: no lock (the caller holds one), no globals, the time is passed in.
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>

using PrivateClock = std::chrono::steady_clock;

// who: a DMR ID (without the hotspot suffix) or an M17 callsign, one of them set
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
};

class CStationTable
{
public:
	// LocationTimeout and ReplyTimeout in minutes; a ReplyTimeout of 0 switches conversations off
	void SetTimeouts(unsigned locationMin, unsigned replyMin);
	// a station was heard: a link never replaces a local entry that is still valid
	void Heard(const SStationId &, const SStationPlace &, PrivateClock::time_point now);
	// a call or message from one station reached the other: they answer each other
	// the way it went, until ReplyTimeout after the last transmission
	void Reached(const SStationId &from, const SStationPlace &, const SStationId &to, const SStationPlace &, PrivateClock::time_point now);
	// where "to" is for a transmission from "from": a conversation first, then the table
	std::optional<SStationPlace> Find(const SStationId &from, const SStationId &to, PrivateClock::time_point now) const;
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
	static std::string Key(const SStationId &);
	static std::string Key(const SStationId &from, const SStationId &to) { return Key(from) + '>' + Key(to); }
	bool Valid(const SEntry &e, PrivateClock::time_point now) const { return now - e.time < m_LocationTimeout; }
	bool Valid(const SConversation &c, PrivateClock::time_point now) const { return now - c.time < m_ReplyTimeout; }

	std::chrono::minutes m_LocationTimeout{1440};
	std::chrono::minutes m_ReplyTimeout{10};
	std::map<std::string, SEntry> m_Location;
	std::map<std::string, SConversation> m_Conversation;
};
