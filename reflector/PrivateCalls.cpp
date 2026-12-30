// PrivateCalls -- private calls between two stations, beside the modules ([Private])
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <algorithm>
#include <functional>
#include <iostream>
#include <vector>

#include "Global.h"
#include "Protocol.h"
#include "PrivateIds.h"
#include "MMDVMClientProtocol.h"
#include "ServiceClient.h"
#include "ThreadName.h"

static CCallsign CallsignOf(const SStationId &id)
{
	if (id.dmrid)
		return CCallsign("", id.dmrid);
	CCallsign cs;
	cs.SetM17(id.callsign);
	return cs;
}

// "N0CALL (1234567)", the ID alone without a callsign for it, an M17 station's callsign
static std::string LogName(const SStationId &id)
{
	if (!id.dmrid)
		return id.callsign.empty() ? "?" : id.callsign;
	const std::string name = CPrivateCalls::StationName(CallsignOf(id));
	return name.empty() ? std::to_string(id.dmrid) : name + " (" + std::to_string(id.dmrid) + ")";
}

std::string CPrivateCalls::SideName(const CClient &client)
{
	const auto *link = dynamic_cast<const CMMDVMClientProtocol *>(client.GetOwnerProtocol());
	return link ? link->GetName() : client.GetProtocolName();
}

const char *CPrivateCalls::MayNotTalk(const SStationId &from, const CClient &source)
{
	switch (g_Access.MayTalk(CallsignOf(from), source, '-'))
	{
	case CAccess::EAnswer::yes:     return nullptr;
	case CAccess::EAnswer::login:	// of MayListen only
	case CAccess::EAnswer::no:      break;
	case CAccess::EAnswer::pending:
	case CAccess::EAnswer::waiting: return "it is not decided yet whether the station may talk (Access)";
	}
	return "the station may not talk (Access)";
}

std::string SPrivateLog::Begin(void) const
{
	return what + ' ' + source + " -> " + target + " from " + LogName(from) + " to " + LogName(to);
}

void SPrivateLog::Write(const std::string &end) const
{
	std::cout << Begin() << (size.empty() ? " " : ", " + size + ", ") << end << std::endl;
}

std::nullptr_t SPrivateLog::Drop(const std::string &why) const
{
	dropped = why;
	Write("dropped: " + why);
	return nullptr;
}

void SPrivateLog::SetCharacters(const std::string &utf8)
{
	// all but the bytes that continue a character
	const auto n = std::count_if(utf8.begin(), utf8.end(), [](char c) { return 0x80 != (c & 0xC0); });
	size = std::to_string(n) + (1 == n ? " character" : " characters");
}

std::string CPrivateCalls::StationName(const CCallsign &cs)
{
	const std::string s = cs.GetLogString();
	return s.substr(0, s.find(' '));
}

static std::string BaseName(const std::string &name)
{
	return name.substr(0, name.find_first_of("-/."));
}

static const SService *ServiceOf(const CClient &client)
{
	return EProtocol::service == client.GetProtocol() ? &static_cast<const CServiceClient &>(client).GetService() : nullptr;
}

// the codec of one side: PCM for a service, a station's is DMR's where it has an ID, else M17's
static ECodecType CodecOf(const CClient &client, const SStationId &id)
{
	return ServiceOf(client) ? ECodecType::usrp : id.dmrid ? ECodecType::dmr : ECodecType::c2_3200;
}

static const char *CodecName(ECodecType codec)
{
	return ECodecType::usrp == codec ? "PCM" : ECodecType::dmr == codec ? "DMR" : "M17";
}

static bool IsM17(const CClient &client)
{
	return EProtocol::m17 == client.GetProtocol();
}

// the protocol instance of a client; the list of protocols is fixed from before
// Start() until after Stop(), so it is read without its lock
static CProtocol *ProtocolOf(const CClient &client)
{
	const CProtocol *owner = client.GetOwnerProtocol();
	for (auto &p : g_Reflector.GetProtocols())
		if (owner ? p.get() == owner : p->GetProtocolType() == client.GetProtocol())
			return p.get();
	return nullptr;
}

////////////////////////////////////////////////////////////////////////////////////////
// start, stop, reload

bool CPrivateCalls::Start(void)
{
	return g_Configure.GetBoolean(g_Keys.priv.enable) ? Enable() : false;
}

void CPrivateCalls::Reload(void)
{
	if (g_Configure.GetBoolean(g_Keys.priv.enable))
		Enable();
	else if (m_Enabled)
		Disable();
}

// the settings, and at the first time the streams with their threads; true on an
// error (what is made stays, the next try makes the rest)
bool CPrivateCalls::Enable(void)
{
	std::map<uint32_t, EDmrTextFormat> formats;
	for (const auto &[id, format] : g_Configure.GetData().at(g_Keys.priv.formats).items())
		formats[uint32_t(std::stoul(id))] = format == "standard" ? EDmrTextFormat::standard : EDmrTextFormat::motorola;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Table.SetFormats(formats);
		m_Table.SetTimeouts(g_Configure.GetUnsigned(g_Keys.priv.locationtimeout), g_Configure.GetUnsigned(g_Keys.priv.replytimeout));
		m_MessageFormat = g_Configure.GetString(g_Keys.priv.messageformat) == "standard" ? EDmrTextFormat::standard : EDmrTextFormat::motorola;
	}
	m_Messages = g_Configure.GetBoolean(g_Keys.priv.messages);
	m_Translate = g_Configure.GetBoolean(g_Keys.priv.translatemessages);
	if (!m_Made)
	{
		const int channels = int(g_Configure.GetUnsigned(g_Keys.priv.channels));
		for (int n = 0; n < kMaxPrivate; n++)
		{
			auto &ch = m_Channel[n];
			if (!ch.stream)
			{
				auto stream = std::make_shared<CPacketStream>(PrivateCode(n));
				// a codec stream only for a channel the transcoder link has
				if (n < channels && std::string::npos != g_TCServer.GetModules().find(PrivateCode(n)) && stream->InitCodecStream())
					return true;
				ch.stream = stream;
			}
			if (!ch.router.valid())
			{
				try
				{
					ch.router = std::async(std::launch::async, &CPrivateCalls::RouterThread, this, n);
				}
				catch (const std::exception &e)
				{
					std::cerr << "Cannot start the thread of private channel " << PrivateLabel(PrivateCode(n)) << ": " << e.what() << std::endl;
					return true;
				}
			}
		}
		m_Channels = channels;
		m_Made = true;
	}
	if (!m_Enabled.exchange(true))
		std::cout << "Private calls: on, up to " << m_Channels << " with a transcoder" << std::endl;
	return false;
}

void CPrivateCalls::Disable(void)
{
	// with the clients locked: an Open() under way ends first, and no other begins
	g_Reflector.GetClients();
	m_Enabled = false;
	g_Reflector.ReleaseClients();
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		// what is heard from now on is not noted: forget it all, it would be out of date
		m_Table.Forget();
		for (auto &ch : m_Channel)
			CutChannel(ch, "cut: private calls were switched off");
	}
	for (int n = 0; n < m_Channels; n++)
		if (g_TCServer.GetFD(PrivateCode(n)) >= 0)
			g_TCServer.Close(PrivateCode(n));
	std::cout << "Private calls: off" << std::endl;
}

void CPrivateCalls::Stop(void)
{
	// no Open() runs after this (Disable): the protocols may go
	g_Reflector.GetClients();
	m_Enabled = false;
	g_Reflector.ReleaseClients();
	for (auto &ch : m_Channel)
	{
		if (!ch.stream)
			continue;
		ch.stream->StopCodecStream();
		ch.stream->Shutdown();
	}
	for (auto &ch : m_Channel)
		if (ch.router.valid())
			ch.router.get();
	// the clients in them go before the plugins that made some
	std::lock_guard<std::mutex> lock(m_Mutex);
	for (auto &ch : m_Channel)
	{
		ch.route.reset();
		ch.before.reset();
	}
}

////////////////////////////////////////////////////////////////////////////////////////
// where the stations are

void CPrivateCalls::Heard(const SStationId &id, const CClient &client, uint8_t slot)
{
	if (!m_Enabled)
		return;
	const auto now = PrivateClock::now();
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Table.Heard(id, { client.GetId(), slot, client.IsLink() }, now);
	if (now - m_Purged > std::chrono::minutes(1))
	{
		m_Table.Purge(now);
		m_Purged = now;
	}
}

void CPrivateCalls::ClientGone(const CClient &client)
{
	if (!m_Made)
		return;
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Table.ClientGone(client.GetId());
	for (auto &ch : m_Channel)
	{
		if (ch.before && ch.before->target.get() == &client)
			ch.before.reset();
		if (!ch.route)
			continue;
		if (ch.route->target.get() == &client && !ch.gone)
		{
			ch.gone = true;
			if (ch.open)
			{
				ch.route->target->AddPrivateCall(-1);
				CutChannel(ch, "cut: the called station's client is gone");
			}
		}
		if (ch.route->source.get() == &client)
			CutChannel(ch, "cut: the caller's client is gone");
	}
}

void CPrivateCalls::CutChannel(SChannel &ch, const std::string &how)
{
	if (!ch.open || ch.stream->IsCut() || ch.stream->IsEnded())
		return;
	std::cout << ch.log << ' ' << how << std::endl;
	ch.stream->Cut();
}

void CPrivateCalls::Cut(char code, const std::string &how, uint16_t streamId)
{
	auto &ch = m_Channel[PrivateIndex(code)];
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (!streamId || ch.streamId == streamId)
		CutChannel(ch, how);
}

void CPrivateCalls::CheckAccess(void)
{
	if (!m_Made)
		return;
	for (auto &ch : m_Channel)
	{
		std::shared_ptr<const SPrivateRoute> route;
		SStationId from;
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			if (!ch.open || !ch.route)
				continue;
			route = ch.route;
			from = ch.from;
		}
		if (!CAccess::IsOver(g_Access.MayTalk(CallsignOf(from), *route->source, '-'))
			&& (!route->target->IsLink() || g_Access.MayLink(route->target->GetProtocol(), '-', false)))
			continue;
		std::lock_guard<std::mutex> lock(m_Mutex);
		if (ch.route == route)
			CutChannel(ch, "cut: the station may not talk any more (Access)");
	}
}

void CPrivateCalls::TargetTalks(char code, uint16_t streamId)
{
	auto &ch = m_Channel[PrivateIndex(code)];
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (!ch.open || ch.talks || (streamId && ch.streamId != streamId))
		return;
	ch.talks = true;
	std::cout << ch.log << " goes on without the called station, it talks itself" << std::endl;
}

// a conversation or where it was heard last (links: also when that was on a link)
bool CPrivateCalls::FindHeard(const SStationId &from, const SStationId &to, SPrivateRoute &route, bool links) const
{
	std::optional<SStationPlace> place;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		place = m_Table.Find(from, to, PrivateClock::now(), links);
	}
	if (!place)
		return false;
	for (auto &client : g_Reflector.GetLockedClients())
		if (client->GetId() == place->client)
		{
			route.target = client;
			route.targetSlot = place->slot;
			return true;
		}
	return false;
}

// a client that has the ID itself, never heard. No service: by its own number or name FindRoute
// found it, a callsign that only the ID database links with its number is a station
bool CPrivateCalls::FindHotspot(const SStationId &to, SPrivateRoute &route)
{
	for (auto &p : g_Reflector.GetProtocols())
	{
		if (!p->CarriesPrivate() || EProtocol::service == p->GetProtocolType())
			continue;
		uint8_t slot = 0;
		if (auto client = p->FindStation(to, slot))
		{
			route.target = client;
			route.targetSlot = slot;
			return true;
		}
	}
	return false;
}

// an M17 client linked under the callsign: exactly, else one with the same base
bool CPrivateCalls::FindM17Client(const std::string &name, SPrivateRoute &route)
{
	for (const bool exact : { true, false })
		for (const auto &client : g_Reflector.GetLockedClients().OfProtocol(EProtocol::m17))
		{
			if (client->IsPeer())
				continue;
			const std::string own = StationName(client->GetCallsign());
			// the caller's own client is not another station of the same base
			if (exact ? own == name : BaseName(own) == BaseName(name) && client != route.source)
			{
				route.target = client;
				route.targetSlot = 0;
				return true;
			}
		}
	return false;
}

// the link that has the ID in its PrivateIds, whole or by a pattern; the pattern with the most
// digits wins, then the first link that is up. True: one has it, route.target is empty when
// none of these is up
bool CPrivateCalls::FindListed(uint32_t dmrid, bool whole, SPrivateRoute &route) const
{
	int best = 0;
	for (auto &p : g_Reflector.GetProtocols())
	{
		const int match = dmrid ? p->MatchPrivateId(dmrid) : 0;
		if (0 == match || match < best || whole != (match == CPrivateIds::kWhole))
			continue;
		if (match > best)
			route.target = nullptr;
		best = match;
		uint8_t slot = 0;
		if (auto client = route.target ? nullptr : p->LinkClient(slot))
		{
			route.target = client;
			route.targetSlot = slot;
		}
	}
	return best > 0;
}

// blocked: the source's calls do not go there
static bool IsBlocked(const CProtocol &target, const CProtocol &source, const CClient &client)
{
	return target.IsSourceBlocked(source.GetProtocolType()) || target.IsSourceClientBlocked(client) || source.BlocksTarget(target);
}

// An ID that a link has in its PrivateIds, whole, is a number of the network: any timeslot of any
// connection to that network with the ID in its list reaches it. When the one of the route is
// taken, the first that is free; the one the two had last comes first. None is free: as it was
void CPrivateCalls::PickFreeSlot(const SStationId &from, const SStationId &to, SPrivateRoute &route) const
{
	struct SPlace { std::shared_ptr<CClient> client; uint8_t slot; CProtocol *protocol; };
	const CProtocol &first = *route.protocol;
	const CProtocol &source = *ProtocolOf(*route.source);
	const auto reaches = [&](const CProtocol &p) {
		return &p == &first || (first.IsSameNetwork(p) && CPrivateIds::kWhole == p.MatchPrivateId(route.to.dmrid) && !IsBlocked(p, source, *route.source));
	};
	std::vector<SPlace> places;
	SPrivateRoute last;
	if (FindHeard(from, to, last, true) && last.target->IsLink())
		if (auto *p = ProtocolOf(*last.target); p && reaches(*p))
			places.push_back({ last.target, last.targetSlot, p });
	const auto add = [&](CProtocol &p) {
		uint8_t slot = 0;
		if (const auto client = p.LinkClient(slot))
		{
			places.push_back({ client, slot, &p });
			if (slot)
				places.push_back({ client, uint8_t(3 - slot), &p });
		}
	};
	add(*route.protocol);
	for (auto &p : g_Reflector.GetProtocols())
		if (&*p != &first && reaches(*p))
			add(*p);
	// one with a message between these two is theirs, what comes now stays behind it
	const auto free = std::find_if(places.begin(), places.end(), [&](const SPlace &p) {
		return p.protocol->WaitsForSlot(*p.client, p.slot, route.pair) || p.protocol->IsPrivateSlotFree(*p.client, p.slot, route.pair);
	});
	if (free == places.end())
		return;
	route.target = free->client;
	route.targetSlot = free->slot;
	route.protocol = free->protocol;
}

std::shared_ptr<const SPrivateRoute> CPrivateCalls::MoveToFreeSlot(const SPrivateRoute &old)
{
	if (!old.anySlot || !ProtocolOf(*old.source))
		return nullptr;
	auto route = std::make_shared<SPrivateRoute>(old);
	PickFreeSlot(old.from, old.to, *route);
	if (route->target == old.target && route->targetSlot == old.targetSlot)
		return nullptr;
	std::lock_guard<std::mutex> lock(m_Mutex);
	Reached(*route, route->from, route->to, false, -1);
	return route;
}

// on a link to another network: the one it was heard on, else the one with a pattern for it,
// else the first that is up and takes any. An own caller only, except to say why a call from
// a link goes nowhere
bool CPrivateCalls::FindOnLink(const SStationId &from, const SStationId &to, const CCallsign &dialled, SPrivateRoute &route) const
{
	for (const uint32_t id : to.dmrid ? std::vector<uint32_t>{ to.dmrid } : HeardIdsOf(dialled, 0))
		if (FindHeard(from, { id, "" }, route, true))
			return true;
	if (route.source->IsLink() || (!to.dmrid && !dialled.GetDmrid()))
		return false;
	if (FindListed(to.dmrid ? to.dmrid : dialled.GetDmrid(), false, route))
		return bool(route.target);
	for (auto &p : g_Reflector.GetProtocols())
	{
		uint8_t slot = 0;
		if (auto client = p->TakesUnknown() && g_Access.MayLink(p->GetProtocolType(), '-', false) ? p->LinkClient(slot) : nullptr)
		{
			route.target = client;
			route.targetSlot = slot;
			return true;
		}
	}
	return false;
}

// the DMR IDs of a callsign (at this client, 0: anywhere), the one heard last first
std::vector<uint32_t> CPrivateCalls::HeardIdsOf(const CCallsign &cs, uint32_t client) const
{
	std::vector<uint32_t> ids, own;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		ids = m_Table.HeardIds(client, PrivateClock::now());
	}
	const auto key = cs.GetKey();
	for (const uint32_t id : ids)
		if (CCallsign("", id).GetKey().l == key.l)
			own.push_back(id);
	return own;
}

// of the two stations in either order, by DMR ID where there is one: the answer
// comes from the other side, which may know them by callsign
void CPrivateCalls::SetPair(SPrivateRoute &route)
{
	const auto key = [](const SStationId &id, const CCallsign &cs)
	{
		const uint32_t dmrid = id.dmrid ? id.dmrid : cs.GetDmrid();
		return dmrid ? std::to_string(dmrid) : id.callsign;
	};
	route.pair = PairOf(key(route.from, route.fromCs), key(route.to, route.toCs));
}

uint64_t CPrivateCalls::PairOf(const std::string &a, const std::string &b)
{
	return std::max<uint64_t>(1, std::hash<std::string>()(std::min(a, b) + '>' + std::max(a, b)));
}

// a service's number or name was dialled. nullptr: dropped and logged
std::shared_ptr<SPrivateRoute> CPrivateCalls::FindService(SPrivateLog &log, const SService &service, std::shared_ptr<SPrivateRoute> route, const SStationId &to) const
{
	const std::string name = "service " + service.id;
	log.target = "Service " + service.id;
	// two programs that answer each other would never stop
	if (ServiceOf(*route->source))
		return log.Drop("a service");
	if (route->source->IsLink() && !service.links)
		return log.Drop("not reachable: " + name + " is not for stations on a link (Links)");
	route->protocol = g_Reflector.GetProtocols().FindByType(EProtocol::service);
	route->target = route->protocol->FindStation(to, route->targetSlot);
	if (!route->target)
		return log.Drop("not reachable: " + name + " is not connected");
	route->to = to;
	// by name or its first number: the same one, as for what it sends
	if (!to.dmrid)
		route->toCs.SetDmrid(service.numbers.front(), false);
	SetPair(*route);
	return route;
}

// The target of a call or message and all the route tells about it; nullptr: dropped
// and logged. The log gets the target as far as it is found
std::shared_ptr<SPrivateRoute> CPrivateCalls::FindRoute(SPrivateLog &log, const SStationId &from, const SStationId &to, const std::shared_ptr<CClient> &source, uint8_t slot)
{
	auto route = std::make_shared<SPrivateRoute>();
	route->source = source;
	route->sourceSlot = slot;
	route->from = from;
	route->fromCs = CallsignOf(from);
	if (const auto service = to.dmrid ? g_Services.Find(to.dmrid) : g_Services.Find(to.callsign))
		return FindService(log, *service, route, to);
	const SService *sender = ServiceOf(*source);	// nullptr: a station
	if (sender)
	{
		// not what the ID database has for its number
		route->fromCs.SetM17(sender->name);
		route->fromCs.SetDmrid(from.dmrid ? from.dmrid : sender->numbers.front(), false);
	}
	const CCallsign dialled = CallsignOf(to);
	const std::string name = StationName(dialled);	// empty: a DMR ID without a callsign

	// an ID that a link has in its PrivateIds goes there and nowhere else
	const bool listed = FindListed(to.dmrid ? to.dmrid : dialled.GetDmrid(), true, *route);
	if (listed && !route->target)
		return log.Drop("not reachable: the connection with this ID in its PrivateIds is down");

	// the conversation or the location of what was dialled, then
	// DMR ID: a hotspot of that ID, then an M17 station of its callsign;
	// callsign: an M17 client, then its DMR ID heard last, else the one of the database.
	// What a link heard comes after all of these: it does not hide a station that is here
	bool heard = !listed && FindHeard(from, to, *route, false);
	bool found = listed || heard;
	if (to.dmrid)
	{
		found = found || FindHotspot(to, *route);
		if (!found && !name.empty())
			found = (heard = FindHeard(from, { 0, name }, *route, false)) || FindM17Client(name, *route);
	}
	else if (!found && !(found = FindM17Client(name, *route)))
	{
		for (const uint32_t id : HeardIdsOf(dialled, 0))
			if ((found = FindHeard(from, { id, "" }, *route, false)))
				break;
		if (!found && dialled.GetDmrid())
			found = FindHotspot({ dialled.GetDmrid(), "" }, *route);
	}
	if (found || FindOnLink(from, to, dialled, *route))
	{
		route->protocol = ProtocolOf(*route->target);
		log.target = SideName(*route->target);
	}
	if (!route->protocol || !route->protocol->CarriesPrivate())
		return log.Drop("not reachable");
	if (source->IsLink() && route->target->IsLink())
		return log.Drop("not reachable: it came in on a link and does not go out on one");
	if (route->target->IsLink() && !g_Access.MayLink(route->target->GetProtocol(), '-', false))
		return log.Drop("not reachable: the link gets no private calls (Access)");
	if (sender && route->target->IsLink() && !sender->links)
		return log.Drop("not reachable: service " + sender->id + " is not for stations on a link (Links)");

	// both as the target's side knows them
	if (IsM17(*route->target))
	{
		route->from = { 0, sender ? sender->name : StationName(route->fromCs) };
		if (route->from.callsign.empty())
			return log.Drop(sender ? "the service has no Name, which M17 needs" : "the caller's ID has no callsign");
		if (sender)	// the answer goes to the name, which is its first number (FindService)
			route->fromCs.SetDmrid(sender->numbers.front(), false);
		// its client's callsign (N0CALL-P when N0CALL was dialled), unless the station
		// was heard with a suffix of its own or behind another one's client
		const std::string own = StationName(route->target->GetCallsign());
		const std::string base = BaseName(name);
		route->to.callsign = (BaseName(own) == base && !(heard && name != base)) ? own : name;
		route->toCs.SetM17(route->to.callsign);
	}
	else
	{
		route->from = { route->fromCs.GetDmrid(), "" };
		if (!route->from.dmrid)
			return log.Drop("the caller has no DMR ID");
		route->fromCs.CutSuffix();
		route->to.dmrid = to.dmrid;
		if (!route->to.dmrid)
		{
			const auto ids = HeardIdsOf(dialled, route->target->GetId());
			route->to.dmrid = ids.empty() ? dialled.GetDmrid() : ids.front();
		}
		if (!route->to.dmrid)
			return log.Drop("the callsign has no DMR ID");
	}

	log.to = route->to;

	if (from == to || route->from == route->to)
		return log.Drop("the caller's own station");
	if (route->target == source && route->targetSlot == slot)
		return log.Drop("both on the same client and slot");
	const CProtocol *src = ProtocolOf(*source);
	if (!src || IsBlocked(*route->protocol, *src, *source))
		return log.Drop("blocked between their protocols (BlockProtocols)");

	SetPair(*route);
	route->anySlot = listed && route->target->IsLink();
	if (route->anySlot)
	{
		PickFreeSlot(from, to, *route);
		log.target = SideName(*route->target);
	}
	return route;
}

// they answer each other this way, whether the other side dials an ID or a callsign
void CPrivateCalls::Reached(const SPrivateRoute &route, const SStationId &from, const SStationId &to, bool ended, int channel)
{
	const auto now = PrivateClock::now();
	const SStationPlace source { route.source->GetId(), route.sourceSlot, route.source->IsLink() };
	const SStationPlace target { route.target->GetId(), route.targetSlot, route.target->IsLink() };
	const auto note = ended ? &CStationTable::Ended : &CStationTable::Reached;
	(m_Table.*note)(route.from, source, route.to, target, now);
	if (!from.dmrid != !route.from.dmrid)	// between DMR and M17: as the caller dialled, too
		(m_Table.*note)(from, source, to, target, now);
	m_Table.KeepChannel(route.pair, channel, source, target, now);
}

// a message to a radio here whose format is another one than the sender's. A network
// translates itself, and between two formats that are not both known it goes as it is
bool CPrivateCalls::Translates(const SPrivateRoute &route) const
{
	if (!m_Translate || route.target->IsLink())
		return false;
	std::lock_guard<std::mutex> lock(m_Mutex);
	const EDmrTextFormat from = m_Table.TextFormat(route.from.dmrid), to = m_Table.TextFormat(route.to.dmrid);
	return EDmrTextFormat::unknown != from && EDmrTextFormat::unknown != to && from != to;
}

std::shared_ptr<const SPrivateRoute> CPrivateCalls::FindMessageTarget(SPrivateLog &log, const SStationId &from, const SStationId &to, std::shared_ptr<CClient> source, uint8_t slot, bool text, bool read)
{
	if (!CarriesMessages())
		return log.Drop("messages are off");
	if (const char *why = MayNotTalk(from, *source))
		return log.Drop(why);
	auto route = FindRoute(log, from, to, source, slot);
	if (!route)
		return nullptr;
	if (const auto *service = ServiceOf(*route->target); service && !service->text)
		return log.Drop("service " + service->id + " takes no texts");
	const CProtocol *own = ProtocolOf(*source);
	if (route->protocol != own)
	{
		if (!route->protocol->CarriesTexts() || !own->CarriesTexts())
			return log.Drop("no messages between their protocols");
		if (!text)
			return log.Drop("no text message, only those go to another protocol");
	}
	// between two DMR sides its bursts go on as they come in, they cannot wait, unless it is translated
	const bool dmr = dynamic_cast<const CDmrPrivateProtocol *>(own) && dynamic_cast<const CDmrPrivateProtocol *>(route->protocol);
	route->translate = dmr && (read || Translates(*route));
	const bool asText = dmr ? route->translate : route->protocol != own;
	const bool waits = asText && route->protocol->WaitsForSlot(*route->target, route->targetSlot, route->pair);
	if (route->targetSlot && !waits && !route->protocol->TakePrivateSlot(*route->target, route->targetSlot, kPrivateData, route->pair, false)
		&& (dmr || !asText))	// a text from another protocol waits for the timeslot (CDmrPrivateProtocol::RunExchange)
		return log.Drop("busy");
	std::lock_guard<std::mutex> lock(m_Mutex);
	Reached(*route, from, to, false, -1);
	return route;
}

void CPrivateCalls::Wrote(uint32_t dmrid, const SDmrFormat &format)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Table.Wrote(dmrid, format);
}

void CPrivateCalls::Registered(uint32_t dmrid)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Table.Registered(dmrid);
}

SDmrFormat CPrivateCalls::TextFormatFor(uint32_t dmrid) const
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	const auto format = m_Table.TextFormat(dmrid);
	return EDmrTextFormat::unknown == format ? SDmrFormat(m_MessageFormat) : format;
}

////////////////////////////////////////////////////////////////////////////////////////
// calls

// dmr: one of the two sides has DMR's codec, the only one here a tcd may lack
int CPrivateCalls::PickStream(bool dmr, bool sameCodec, uint64_t pair) const
{
	const auto now = PrivateClock::now();
	std::vector<SPoolEntry> pool(m_Channel.size());
	int own;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		own = m_Table.Channel(pair, now);
		for (size_t n = 0; n < pool.size(); n++)
			pool[n] = { m_Channel[n].open, false, m_Table.IsKept(int(n), now), m_Channel[n].closed };
	}
	// g_TCServer only for the free ones: a channel's codec thread that sends to a hung
	// tcd holds the channel's lock there for seconds, and the clients are locked here.
	// It may still do so for the last call: such a channel is not free
	for (size_t n = 0; n < pool.size(); n++)
	{
		const char code = PrivateCode(int(n));
		auto &stream = *m_Channel[n].stream;
		if (pool[n].open)
			continue;
		if (!stream.IsCodecPipelineEmpty())
			pool[n].open = true;
		else
			pool[n].transcoder = stream.HasCodecStream() && g_Reflector.IsTranscoded(code) && (!dmr || g_TCServer.HasVocoder(code, ECodecType::dmr));
	}
	return PickPrivateStream(pool, sameCodec, own);
}

// what Open and FindCallTarget ask alike: the route, both codecs and the channel to take
std::shared_ptr<SPrivateRoute> CPrivateCalls::FindCallRoute(SPrivateLog &log, const SStationId &from, const SStationId &to, const std::shared_ptr<CClient> &source, uint8_t slot, ECodecType &sourceCodec, ECodecType &targetCodec, int &channel)
{
	if (!m_Enabled)
		return log.Drop("private calls were switched off");
	if (const char *why = MayNotTalk(from, *source))
		return log.Drop(why);
	if (!source->IsLink() && g_Reflector.GetAprs().IsNumber(to.dmrid))
		return log.Drop("a number of [APRS] takes no calls");
	auto route = FindRoute(log, from, to, source, slot);
	if (!route)
		return nullptr;
	if (const auto *service = ServiceOf(*route->target); service && !service->voice)
		return log.Drop("service " + service->id + " takes no calls");
	sourceCodec = CodecOf(*source, from);
	targetCodec = CodecOf(*route->target, route->to);
	channel = PickStream(ECodecType::dmr == sourceCodec || ECodecType::dmr == targetCodec, sourceCodec == targetCodec, route->pair);
	if (channel < 0)
		return log.Drop("no transcoder channel free");
	return route;
}

std::shared_ptr<const SPrivateRoute> CPrivateCalls::FindCallTarget(SPrivateLog &log, const SStationId &from, const SStationId &to, std::shared_ptr<CClient> source, uint8_t slot)
{
	ECodecType sourceCodec, targetCodec;
	int channel;
	const auto route = FindCallRoute(log, from, to, source, slot, sourceCodec, targetCodec, channel);
	if (route && !route->protocol->IsPrivateSlotFree(*route->target, route->targetSlot, route->pair))
		return log.Drop("busy");
	return route;
}

std::shared_ptr<CPacketStream> CPrivateCalls::Open(std::unique_ptr<CDvHeaderPacket> &header, const SStationId &from, const SStationId &to, std::shared_ptr<CClient> source, uint8_t slot, std::string *dropped)
{
	SPrivateLog log { "Private call", SideName(*source), from, to };
	const auto drop = [&](const std::string &why) -> std::nullptr_t
	{
		log.Drop(why);
		if (dropped)
			*dropped = why;
		return nullptr;
	};
	const uint16_t sid = header->GetStreamId();
	if (0 == sid || g_Reflector.IsStreamIdOpen(sid))
		return drop("its stream id is zero or in use (a loop?)");
	ECodecType sourceCodec, targetCodec;
	int n;
	const auto route = FindCallRoute(log, from, to, source, slot, sourceCodec, targetCodec, n);
	if (!route && dropped)
		*dropped = log.dropped;
	if (!route)
		return nullptr;
	const bool sameCodec = sourceCodec == targetCodec;
	const char code = PrivateCode(n);

	auto &ch = m_Channel[n];
	header->SetPacketModule(code);
	header->SetMyCallsign(route->fromCs);
	if (!ch.stream->OpenPacketStream(*header, source, false, targetCodec))
		return drop("its channel is in use");
	// the slots last, so that only a call that runs has them. Nothing was pushed until
	// then: closed again, the stream is as it was before
	const char *why = nullptr;
	if (!sameCodec && !ch.stream->IsTranscoding())	// its tcd went just now
		why = "no transcoder channel free";
	else if (!route->protocol->TakePrivateSlot(*route->target, route->targetSlot, code, route->pair, false))
		why = "busy";
	if (why)
	{
		ch.stream->ClosePacketStream();
		return drop(why);
	}
	ProtocolOf(*source)->TakePrivateSlot(*source, slot, code, route->pair, true);
	source->AddPrivateCall(1);
	route->target->AddPrivateCall(1);
	log.what += ' ' + PrivateLabel(code);
	const std::string begin = log.Begin();	// outside the lock
	{
		// before the header goes to the router, which asks for the route
		std::lock_guard<std::mutex> lock(m_Mutex);
		ch.before = ch.gone ? nullptr : ch.route;
		ch.streamIdBefore = ch.streamId;
		ch.route = route;
		ch.streamId = sid;
		ch.from = from;
		ch.to = to;
		ch.open = true;
		ch.gone = false;
		ch.talks = false;
		ch.log = begin;
		ch.opened = PrivateClock::now();
		Reached(*route, from, to, false, n);
	}
	std::cout << begin << " started, ";
	if (!ch.stream->IsTranscoding())
		std::cout << "without transcoder" << std::endl;
	else if (sameCodec)
		std::cout << "through tcd, level only" << std::endl;
	else
		std::cout << "transcoded " << CodecName(sourceCodec) << " to " << CodecName(targetCodec) << std::endl;
	ch.stream->Push(std::move(header));
	return ch.stream;
}

void CPrivateCalls::Close(std::shared_ptr<CPacketStream> stream)
{
	auto &ch = m_Channel[PrivateIndex(stream->GetModule())];
	stream->ClosePacketStream();	// ch.open keeps the channel until the end of this

	// the clients: a client is not removed between its last call here and the table
	g_Reflector.GetClients();
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		if (ch.open)
		{
			const auto now = PrivateClock::now();
			// no route: Stop() has dropped it
			if (ch.route)
			{
				ch.route->source->AddPrivateCall(-1);
				if (!ch.gone)
				{
					ch.route->target->AddPrivateCall(-1);
					if (m_Enabled)
						Reached(*ch.route, ch.from, ch.to, true, PrivateIndex(stream->GetModule()));	// the time for the answer begins
				}
			}
			ch.open = false;
			ch.closed = now;
			std::cout << ch.log << " ended after " << std::chrono::duration_cast<std::chrono::seconds>(now - ch.opened).count() << " s" << std::endl;
		}
	}
	g_Reflector.ReleaseClients();
}

std::shared_ptr<const SPrivateRoute> CPrivateCalls::GetRoute(char code, uint16_t streamId) const
{
	if (!IsPrivateCode(code))
		return nullptr;
	const auto &ch = m_Channel[PrivateIndex(code)];
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (!streamId || ch.streamId == streamId)
		return ch.gone ? nullptr : ch.route;
	return ch.streamIdBefore == streamId ? ch.before : nullptr;
}

bool CPrivateCalls::IsOpen(char code, uint64_t pair) const
{
	if (!IsPrivateCode(code))
		return false;
	std::lock_guard<std::mutex> lock(m_Mutex);
	const auto &ch = m_Channel[PrivateIndex(code)];
	return ch.open && (!pair || (ch.route && ch.route->pair == pair));
}

bool CPrivateCalls::IsStreamIdOpen(uint16_t streamid) const
{
	if (!m_Made)
		return false;
	return std::any_of(m_Channel.begin(), m_Channel.end(), [streamid](const SChannel &ch) { return ch.stream->GetStreamId() == streamid && ch.stream->IsOpen(); });
}

void CPrivateCalls::RouterThread(int n)
{
	const char code = PrivateCode(n);
	SetThreadName("urfd-router-" + PrivateLabel(code));
	const auto stream = m_Channel[n].stream;
	// until Stop(), and what is queued then still goes out
	while (auto packet = stream->PopWait())
	{
		const bool last = packet->IsDvFrame() && packet->IsLastPacket();
		const uint16_t streamid = packet->GetStreamId();
		packet->SetPacketModule(code);
		if (const auto route = GetRoute(code, streamid))
			route->protocol->Push(std::move(packet));
		// the last packet is out: the stream can close (CProtocol::CheckStreamsTimeout)
		if (last)
			stream->SetLastRouted(streamid);
	}
}
