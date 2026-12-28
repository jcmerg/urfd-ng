// StationTable -- where a station is, for private calls and messages
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include "StationTable.h"
#include <algorithm>
#include <iterator>
#include <utility>

std::string CStationTable::Key(const SStationId &id)
{
	return id.dmrid ? "#" + std::to_string(id.dmrid) : "c" + id.callsign;
}

void CStationTable::SetTimeouts(unsigned locationMin, unsigned replyMin)
{
	m_LocationTimeout = std::chrono::minutes(locationMin);
	m_ReplyTimeout = std::chrono::minutes(replyMin);
}

void CStationTable::Heard(const SStationId &id, const SStationPlace &place, PrivateClock::time_point now)
{
	auto it = m_Location.find(Key(id));
	if (it == m_Location.end())
		m_Location.emplace(Key(id), SEntry{place, now});
	else if (!place.link || it->second.place.link || !Valid(it->second, now))
		it->second = SEntry{place, now};
}

void CStationTable::Reached(const SStationId &from, const SStationPlace &fromPlace, const SStationId &to, const SStationPlace &toPlace, PrivateClock::time_point now)
{
	if (m_ReplyTimeout.count() == 0)
		return;
	SConversation way{ toPlace, { fromPlace.client, toPlace.client }, now };
	const auto it = m_Conversation.find(Key(from, to));
	if (it != m_Conversation.end() && Valid(it->second, now) && it->second.place == toPlace)
		way.time = it->second.time;
	m_Conversation[Key(from, to)] = way;
	Ended(from, fromPlace, to, toPlace, now);
}

void CStationTable::Ended(const SStationId &from, const SStationPlace &fromPlace, const SStationId &to, const SStationPlace &toPlace, PrivateClock::time_point now)
{
	if (m_ReplyTimeout.count())
		m_Conversation[Key(to, from)] = SConversation{ fromPlace, { fromPlace.client, toPlace.client }, now };
}

std::optional<SStationPlace> CStationTable::Find(const SStationId &from, const SStationId &to, PrivateClock::time_point now, bool links) const
{
	const auto c = m_Conversation.find(Key(from, to));
	if (c != m_Conversation.end() && Valid(c->second, now))
		return c->second.place;
	const auto e = m_Location.find(Key(to));
	if (e != m_Location.end() && Valid(e->second, now) && (links || !e->second.place.link))
		return e->second.place;
	return std::nullopt;
}

std::vector<uint32_t> CStationTable::HeardIds(uint32_t client, PrivateClock::time_point now) const
{
	std::vector<std::pair<PrivateClock::time_point, uint32_t>> heard;
	for (const auto &[key, e] : m_Location)
		if (key[0] == '#' && Valid(e, now) && (0 == client || e.place.client == client))
			heard.emplace_back(e.time, uint32_t(std::stoul(key.substr(1))));
	std::sort(heard.rbegin(), heard.rend());
	std::vector<uint32_t> ids;
	for (const auto &h : heard)
		ids.push_back(h.second);
	return ids;
}

void CStationTable::SetFormat(uint32_t dmrid, EDmrTextFormat format, bool wrote)
{
	m_Format[dmrid] = SFormat{format, wrote, m_FormatOrder++};
	if (m_Format.size() > kMaxFormats)
		m_Format.erase(std::min_element(m_Format.begin(), m_Format.end(), [](const auto &a, const auto &b) { return a.second.order < b.second.order; }));
}

void CStationTable::Wrote(uint32_t dmrid, EDmrTextFormat format)
{
	SetFormat(dmrid, format, true);
}

void CStationTable::Registered(uint32_t dmrid)
{
	const auto it = m_Format.find(dmrid);
	if (it == m_Format.end() || !it->second.wrote)
		SetFormat(dmrid, EDmrTextFormat::motorola, false);
}

EDmrTextFormat CStationTable::TextFormat(uint32_t dmrid) const
{
	if (const auto set = m_SetFormat.find(dmrid); set != m_SetFormat.end())
		return set->second;
	const auto it = m_Format.find(dmrid);
	return it != m_Format.end() ? it->second.format : EDmrTextFormat::unknown;
}

void CStationTable::Forget(void)
{
	m_Location.clear();
	m_Conversation.clear();
}

void CStationTable::ClientGone(uint32_t client)
{
	for (auto it = m_Location.begin(); it != m_Location.end();)
		it = (it->second.place.client == client) ? m_Location.erase(it) : std::next(it);
	for (auto it = m_Conversation.begin(); it != m_Conversation.end();)
		it = (it->second.clients[0] == client || it->second.clients[1] == client) ? m_Conversation.erase(it) : std::next(it);
}

void CStationTable::Purge(PrivateClock::time_point now)
{
	for (auto it = m_Location.begin(); it != m_Location.end();)
		it = Valid(it->second, now) ? std::next(it) : m_Location.erase(it);
	for (auto it = m_Conversation.begin(); it != m_Conversation.end();)
		it = Valid(it->second, now) ? std::next(it) : m_Conversation.erase(it);
}

int PickPrivateStream(const std::vector<SPoolEntry> &pool, bool sameCodec, PrivateClock::time_point now)
{
	int best = -1;
	for (int i = 0; i < int(pool.size()); i++)
	{
		const auto &e = pool[i];
		if (!e.IsFree(now) || (!e.transcoder && !sameCodec))
			continue;
		if (best < 0 || (e.transcoder != pool[best].transcoder ? e.transcoder : e.closed < pool[best].closed))
			best = i;
	}
	return best;
}
