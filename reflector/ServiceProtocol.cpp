// ServiceProtocol -- texts and calls between the stations and the operator's programs
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <algorithm>
#include <cstring>

#include "Global.h"
#include "Plugins.h"
#include "ServiceProtocol.h"

// a call in which nobody talks is over
static constexpr std::chrono::seconds kCallQuiet { 20 };
// so long after a transmission a module is not free for a program: stations come first
static constexpr std::chrono::seconds kModuleQuiet { 5 };

////////////////////////////////////////////////////////////////////////////////////////
// start, reload

bool CServiceProtocol::Initialize(const char *, const EProtocol ptype, const uint16_t, const bool, const bool)
{
	m_ProtocolType = ptype;
	// no program connects before the protocols are there, and the hub stops before they go
	g_Services.SetHandler("hello", [this](const SService &s, uint32_t login, const nlohmann::json &) { OnHello(s, login); });
	g_Services.SetHandler("send_text", [this](const SService &s, uint32_t login, const nlohmann::json &m) { OnSendText(s, login, m); });
	g_Services.SetHandler("call", [this](const SService &s, uint32_t login, const nlohmann::json &m) { OnCall(s, login, m); });
	for (const char *type : { "talk_start", "talk_end", "hangup", "reject" })
		g_Services.SetHandler(type, [this](const SService &s, uint32_t login, const nlohmann::json &m) { OnCallMessage(s, login, m); });
	for (const char *type : { "announce_start", "announce_end" })
		g_Services.SetHandler(type, [this](const SService &s, uint32_t login, const nlohmann::json &m) { OnAnnounce(s, login, m); });
	g_Services.SetAudioHandler([this](const SService &s, uint32_t login, uint32_t call, const int16_t *pcm) { OnAudio(s, login, call, pcm); });
	g_Services.SetGoneHandler([this](const SService &s) { OnGone(s); });
	return !g_Services.IsEnabled() || Run();
}

bool CServiceProtocol::Run(void)
{
	m_Running = CProtocol::Initialize(nullptr, m_ProtocolType, 0, false, false);
	return m_Running;
}

void CServiceProtocol::Reload(void)
{
	if (g_Services.IsEnabled() && !m_Running)
		Run();
}

void CServiceProtocol::Task(void)
{
	bool ready4, ready6;
	Wait(-1, -1, WaitTime(), ready4, ready6);	// what there is to do wakes it
	DoAll();
	HandleTexts();
	HandleQueue();
	SendAudio();
	CheckStreamsTimeout();
	CheckCalls();
	CheckModules();
}

// until the next audio of a program is due, a stream that is over can close or a module is free
int CServiceProtocol::WaitTime(void) const
{
	auto wait = std::chrono::milliseconds(m_Streams.empty() ? 1000 : PROTOCOL_TICK);
	const auto now = CServicePacer::Clock::now();
	const auto until = [&](CServicePacer::Clock::time_point due) { wait = std::min(wait, std::max(std::chrono::milliseconds(0), std::chrono::ceil<std::chrono::milliseconds>(due - now))); };
	for (const auto &[number, call] : m_Calls)
		if (call.talk.out)
			until(call.talk.pacer.Due());
	for (const auto &[number, announcement] : m_Announcements)
		until(announcement.talk.pacer.Due());
	for (const auto &[module, due] : m_Busy)
		if (due != CServicePacer::Clock::time_point::max())
			until(due);
	return int(wait.count());
}

void CServiceProtocol::Do(std::function<void()> what)
{
	{
		std::lock_guard<std::mutex> lock(m_DoMutex);
		m_Do.push_back(std::move(what));
	}
	Wake();
}

void CServiceProtocol::DoAll(void)
{
	std::vector<std::function<void()>> list;
	{
		std::lock_guard<std::mutex> lock(m_DoMutex);
		list.swap(m_Do);
	}
	for (const auto &what : list)
		what();
}

////////////////////////////////////////////////////////////////////////////////////////
// the programs

static uint32_t DmridOf(const SService &service)
{
	CCallsign cs;
	cs.SetCallsign(service.callsign, false);
	g_LDid.Lock();
	const uint32_t id = g_LDid.FindDmrid(cs.GetKey());
	g_LDid.Unlock();
	return id;
}

static nlohmann::json ModuleFree(char module, bool free)
{
	return { { "type", "module_free" }, { "module", std::string(1, module) }, { "free", free } };
}

void CServiceProtocol::OnHello(const SService &service, uint32_t login)
{
	if (service.access)
		g_Access.OnService(login);
	if (service.credentials)
		g_Credentials.OnService(login);
	if (!service.text && !service.voice && !service.announce && !service.listen)
		return;
	// what the dashboard shows
	CCallsign cs;
	if (service.callsign.empty())
		cs.SetM17(service.name);
	else
		cs.SetCallsign(service.callsign, false);
	if (service.announce && !DmridOf(service))
		std::cerr << "Service " << service.id << ": " << service.callsign << " is not in the DMR ID database, on DMR it is heard with FallbackDmrId or not at all" << std::endl;
	const auto client = std::make_shared<CServiceClient>(service, login, cs);
	g_Reflector.GetClients()->AddClient(client);
	m_Clients[service.id] = client;
	SetListened();
	g_Reflector.ReleaseClients();
	if (service.announce)
		Do([this, client] {
			for (const char m : client->GetService().modules)
			{
				const auto stream = g_Reflector.GetStream(m);
				g_Services.Send(client->GetLogin(), ModuleFree(m, !m_Busy.count(m) && stream && !stream->IsOpen()));
			}
		});
}

// with the clients locked
void CServiceProtocol::SetListened(void)
{
	uint32_t modules = 0;
	for (const auto &[id, client] : m_Clients)
		if (client->GetService().listen)
			for (const char m : client->GetService().modules)
				modules |= 1u << (m - 'A');
	m_Listened = modules;
}

void CServiceProtocol::OnGone(const SService &service)
{
	if (service.access)
		g_Access.OnService(0);
	if (service.credentials)
		g_Credentials.OnService(0);
	const auto it = m_Clients.find(service.id);
	if (it == m_Clients.end())
		return;
	const auto client = it->second;
	g_Reflector.GetClients()->RemoveClient(client);
	m_Clients.erase(it);
	SetListened();
	g_Reflector.ReleaseClients();
	Do([this, client] { EndCallsOf(client); });
}

std::shared_ptr<CClient> CServiceProtocol::FindStation(const SStationId &id, uint8_t &slot)
{
	slot = 0;
	for (const auto &[name, client] : m_Clients)
	{
		const auto &s = client->GetService();
		if (id.dmrid ? s.numbers.end() != std::find(s.numbers.begin(), s.numbers.end(), id.dmrid) : id.callsign == s.name)
			return client;
	}
	return nullptr;
}

////////////////////////////////////////////////////////////////////////////////////////
// texts to a program

static nlohmann::json StationJson(const SStationId &id)
{
	return id.dmrid ? nlohmann::json(id.dmrid) : nlohmann::json(id.callsign);
}

std::string CServiceProtocol::Via(EProtocol p)
{
	if (IsPluginProtocol(p))
		return g_Plugins.GetName(p);
	return EProtocol::m17 == p ? "m17" : "hotspot";
}

// "from" of a station's text or call
static nlohmann::json FromJson(const SPrivateRoute &r)
{
	const uint32_t id = r.fromCs.GetDmrid();
	return {
		{ "id", id },
		{ "call", r.from.dmrid ? CPrivateCalls::StationName(r.fromCs) : r.from.callsign },
		{ "mode", r.from.dmrid ? "DMR" : "M17" },
		{ "via", r.source->IsLink() ? "link" : CServiceProtocol::Via(r.source->GetProtocol()) },
		{ "auth", r.source->GetAuth(id) } };
}

void CServiceProtocol::DeliverText(const SPrivateText &text)
{
	const auto &r = *text.route;
	const auto &client = static_cast<const CServiceClient &>(*r.target);
	if (!g_Services.Send(client.GetLogin(), { { "type", "text" }, { "to", StationJson(r.to) }, { "from", FromJson(r) }, { "text", text.utf8 } }))
		text.Drop("not reachable: service " + client.GetService().id + " is not connected");
	else
		text.Deliver("delivered");
}

////////////////////////////////////////////////////////////////////////////////////////
// texts from a program

void CServiceProtocol::OnSendText(const SService &service, uint32_t login, const nlohmann::json &message)
{
	const auto ref = message.value("ref", nlohmann::json());
	SServiceText text;
	std::string wrong;
	if (!service.text)
		wrong = "not allowed (Allow = text)";
	else if (!m_Rates[service.id].Take(service.rate, std::chrono::steady_clock::now()))
		wrong = "rate";
	else
		wrong = ParseSendText(message, service, text);
	if (!wrong.empty())
		g_Services.Send(login, ServiceError(ref, wrong));
	else
		Do([this, client = m_Clients.at(service.id), ref, text] { SendText(client, ref, text); });
}

static const char *ResultName(ETextResult result)
{
	switch (result)
	{
	case ETextResult::delivered:   return "delivered";
	case ETextResult::confirmed:   return "confirmed";
	case ETextResult::unconfirmed: return "unconfirmed";
	case ETextResult::failed:      break;
	}
	return "failed";
}

void CServiceProtocol::SendText(const Client &client, const nlohmann::json &ref, const SServiceText &t)
{
	SPrivateText text;
	text.log = { "Private message", client->GetProtocolName(), t.from, t.to };
	text.log.SetCharacters(t.text);
	text.utf8 = t.text;
	text.result = [client, ref](ETextResult result, const std::string &reason)
	{
		auto m = ServiceAnswer("text_result", ref);
		m["result"] = ResultName(result);
		if (!reason.empty())
			m["reason"] = reason;
		g_Services.Send(client->GetLogin(), m);
	};
	g_Reflector.GetClients();
	text.route = g_Private.FindMessageTarget(text.log, t.from, t.to, client, 0);
	g_Reflector.ReleaseClients();
	if (!text.route)
		text.result(ETextResult::failed, text.log.dropped);	// it is logged
	else if (!text.route->protocol->PushText(text))
		text.Drop("too many messages wait");
}

////////////////////////////////////////////////////////////////////////////////////////
// calls: what the program sends, on the hub's thread

void CServiceProtocol::OnCall(const SService &service, uint32_t login, const nlohmann::json &message)
{
	const auto ref = message.value("ref", nlohmann::json());
	SServiceText parties;
	const std::string wrong = service.voice ? ParseParties(message, service, parties) : "not allowed (Allow = voice)";
	if (!wrong.empty())
		g_Services.Send(login, ServiceError(ref, wrong));
	else
		Do([this, client = m_Clients.at(service.id), ref, parties] { MakeCall(client, ref, parties); });
}

void CServiceProtocol::OnCallMessage(const SService &service, uint32_t login, const nlohmann::json &message)
{
	const auto ref = message.value("ref", nlohmann::json());
	if (!service.voice)
	{
		g_Services.Send(login, ServiceError(ref, "not allowed (Allow = voice)"));
		return;
	}
	Do([this, client = m_Clients.at(service.id), ref, type = message["type"].get<std::string>(), number = message.value("call", 0u)]
	{
		SCall *call = FindCall(client, number);
		if (!call)
		{
			auto error = ServiceError(ref, "there is no such call");
			error["call"] = number;
			g_Services.Send(client->GetLogin(), error);
		}
		else if (type == "talk_start")
			StartTalk(*call);
		else if (type == "talk_end")
			call->talk.pacer.End();
		else
			EndCall(m_Calls.find(number), type == "reject" ? "rejected" : "hangup");
	});
}

void CServiceProtocol::OnAnnounce(const SService &service, uint32_t login, const nlohmann::json &message)
{
	const auto ref = message.value("ref", nlohmann::json());
	if (!service.announce)
	{
		g_Services.Send(login, ServiceError(ref, "not allowed (Allow = announce)"));
		return;
	}
	const auto &client = m_Clients.at(service.id);
	if (message["type"] == "announce_end")
	{
		// one that is over already is what it wants
		Do([this, client, number = message.value("call", 0u)] {
			const auto it = m_Announcements.find(number);
			if (it != m_Announcements.end() && it->second.client == client)
				it->second.talk.pacer.End();
		});
		return;
	}
	const std::string module = message.value("module", "");
	if (module.size() != 1 || std::string::npos == service.modules.find(module))
		g_Services.Send(login, ServiceError(ref, "module: one of this service's Modules"));
	else
		Do([this, client, ref, m = module[0], analog = message.value("analog", false)] { StartAnnouncement(client, ref, m, analog); });
}

void CServiceProtocol::OnAudio(const SService &service, uint32_t, uint32_t number, const int16_t *pcm)
{
	if (!service.voice && !service.announce)
		return;
	CServicePacer::Frame frame;
	std::copy(pcm, pcm + frame.size(), frame.begin());
	Do([this, client = m_Clients.at(service.id), number, frame]
	{
		// outside a talk it goes nowhere: a station that began to talk has ended one while the
		// program did not know yet
		STalk *talk = nullptr;
		const auto it = m_Announcements.find(number);
		if (SCall *call = FindCall(client, number))
			talk = &call->talk;
		else if (it != m_Announcements.end() && it->second.client == client)
			talk = &it->second.talk;
		if (talk && talk->out && CServicePacer::EAdd::full == talk->pacer.Add(frame))
			Tell(client, number, "error", "too fast");
	});
}

////////////////////////////////////////////////////////////////////////////////////////
// calls: this protocol's thread

void CServiceProtocol::Tell(const Client &client, uint32_t number, const char *type, const std::string &reason)
{
	nlohmann::json m = { { "type", type }, { "call", number } };
	if (!reason.empty())
		m["reason"] = reason;
	g_Services.Send(client->GetLogin(), m);
}

CServiceProtocol::SCall *CServiceProtocol::FindCall(const Client &client, uint32_t number)
{
	const auto it = m_Calls.find(number);
	return it != m_Calls.end() && it->second.client == client ? &it->second : nullptr;
}

bool CServiceProtocol::TakePrivateSlot(CClient &client, uint8_t, char, uint64_t pair, bool own)
{
	return own || static_cast<CServiceClient &>(client).TakeCall(pair);
}

void CServiceProtocol::MakeCall(const Client &client, const nlohmann::json &ref, const SServiceText &t)
{
	SPrivateLog log { "Private call", client->GetProtocolName(), t.from, t.to };
	g_Reflector.GetClients();
	auto route = g_Private.FindCallTarget(log, t.from, t.to, client, 0);
	bool busy = !route && log.dropped == "busy";
	if (route && (client->HasCall(route->pair) || !client->TakeCall(route->pair)))
	{
		busy = true;
		log.Drop(client->HasCall(route->pair) ? "the two are in a call already" : "the service has no more calls at the same time (Calls)");
		route = nullptr;
	}
	g_Reflector.ReleaseClients();

	auto m = ServiceAnswer("call_state", ref);
	m["state"] = route ? "up" : busy ? "busy" : "unreachable";
	if (route)
	{
		const uint32_t number = ++m_LastCall;
		m_Calls.emplace(number, SCall { number, client, route->pair, t.from, t.to, route->target->GetId() });
		m_Calls.at(number).open = true;
		m["call"] = number;
	}
	else
		m["reason"] = log.dropped;
	g_Services.Send(client->GetLogin(), m);
}

void CServiceProtocol::OnStationTalks(char code, uint16_t streamId)
{
	const auto route = g_Private.GetRoute(code, streamId);
	if (!route)
		return;		// the program is gone
	const auto client = std::static_pointer_cast<CServiceClient>(route->target);
	const auto it = std::find_if(m_Calls.begin(), m_Calls.end(), [&](const auto &c) { return c.second.client == client && c.second.pair == route->pair; });
	SCall *call = it != m_Calls.end() ? &it->second : nullptr;
	if (call)
	{
		if (call->talk.out)
			EndTalk(call->talk);
		if (call->in)
			Tell(client, call->number, "talk_end");
		call->service = route->to;
		call->station = route->from;
		call->place = route->source->GetId();
		Tell(client, call->number, "talk_start");
	}
	else
	{
		// the call before it may have ended just now and given the place back
		g_Reflector.GetClients();
		client->KeepCall(route->pair);
		g_Reflector.ReleaseClients();
		const uint32_t number = ++m_LastCall;
		call = &m_Calls.emplace(number, SCall { number, client, route->pair, route->to, route->from, route->source->GetId() }).first->second;
		g_Services.Send(client->GetLogin(), { { "type", "call_start" }, { "call", number }, { "to", StationJson(route->to) }, { "from", FromJson(*route) } });
	}
	call->in = streamId;
	call->code = code;
}

// the stations' transmissions
void CServiceProtocol::HandleQueue(void)
{
	while (!m_Queue.IsEmpty())
	{
		const auto packet = m_Queue.Pop();
		const char code = packet->GetPacketModule();
		if (!IsPrivateCode(code))
		{
			HandleModulePacket(*packet);
			continue;
		}
		const uint16_t streamId = packet->GetStreamId();
		if (packet->IsDvHeader())
		{
			OnStationTalks(code, streamId);
			continue;
		}
		for (auto &[number, call] : m_Calls)
		{
			if (call.in != streamId || call.code != code)
				continue;
			int16_t pcm[kServiceSamples];
			memcpy(pcm, static_cast<const CDvFramePacket &>(*packet).GetCodecData(ECodecType::usrp), sizeof(pcm));
			g_Services.SendAudio(call.client->GetLogin(), number, pcm);
			if (packet->IsLastPacket())
			{
				call.in = 0;
				call.quiet = CServicePacer::Clock::now();
				Tell(call.client, number, "talk_end");
			}
			break;
		}
	}
}

// the program talks: a private call goes out
void CServiceProtocol::StartTalk(SCall &call)
{
	if (call.in)
	{
		Tell(call.client, call.number, "error", "busy");
		return;
	}
	if (call.talk.out)
	{
		call.talk.pacer.GoOn();	// its last one still goes out
		return;
	}
	// the last talk between the two may still be on its way through tcd: its end goes out before
	// this one takes the slot, and its channel is free again
	for (auto it = m_Streams.begin(); it != m_Streams.end(); )
	{
		const auto route = g_Private.GetRoute(it->second->GetModule(), it->first);
		it = route && route->pair == call.pair ? CloseStreamAt(it) : std::next(it);
	}
	const uint16_t streamId = FreeStreamId([this] { return uint16_t(0x5E00 | m_StreamCounter++); });
	// g_Private.Open sets who calls
	auto header = std::unique_ptr<CDvHeaderPacket>(new CDvHeaderPacket(call.client->GetCallsign(), CCallsign("CQCQCQ"), m_ReflectorCallsign, m_ReflectorCallsign, streamId, true));
	std::string dropped;
	std::shared_ptr<CPacketStream> stream;
	const bool there = g_Reflector.GetClients()->IsClient(call.client);
	if (there)
		stream = g_Private.Open(header, call.service, call.station, call.client, 0, &dropped);
	g_Reflector.ReleaseClients();
	if (!there)
		return;		// EndCallsOf follows
	if (!stream)
	{
		Tell(call.client, call.number, "error", dropped);
		return;
	}
	m_Streams[streamId] = stream;
	if (const auto route = g_Private.GetRoute(stream->GetModule(), streamId))
		call.place = route->target->GetId();
	call.talk.out = streamId;
	call.talk.pacer.Start(CServicePacer::Clock::now());
}

// its last frame; CheckStreamsTimeout closes the stream once that is out
void CServiceProtocol::EndTalk(STalk &talk)
{
	const auto it = m_Streams.find(talk.out);
	if (it != m_Streams.end())
	{
		const int16_t silence[kServiceSamples] = {};
		auto frame = std::unique_ptr<CPacket>(new CDvFramePacket(silence, talk.out, true, talk.codec));
		frame->SetPacketModule(it->second->GetModule());
		it->second->Push(std::move(frame));
	}
	talk.out = 0;
}

// what is due of its audio. Why it is over now, empty when the program said so; nullptr: it goes on
const char *CServiceProtocol::SendDue(STalk &talk)
{
	const auto now = CServicePacer::Clock::now();
	const auto it = m_Streams.find(talk.out);
	if (it == m_Streams.end() || it->second->IsCut() || it->second->IsOverMaxTx())
	{
		// CheckStreamsTimeout ends it
		talk.out = 0;
		return it != m_Streams.end() && it->second->IsOverMaxTx() ? "maxtx" : "cut";
	}
	CServicePacer::Frame pcm;
	auto next = talk.pacer.Next(now, pcm);
	for ( ; CServicePacer::ENext::frame == next; next = talk.pacer.Next(now, pcm))
	{
		auto frame = std::unique_ptr<CPacket>(new CDvFramePacket(pcm.data(), talk.out, false, talk.codec));
		frame->SetPacketModule(it->second->GetModule());
		it->second->Push(std::move(frame));
	}
	if (CServicePacer::ENext::over != next)
		return nullptr;
	EndTalk(talk);
	return talk.pacer.IsEnding() ? "" : "no audio";
}

void CServiceProtocol::SendAudio(void)
{
	for (auto &[number, call] : m_Calls)
	{
		if (!call.talk.out)
			continue;
		if (const char *over = SendDue(call.talk))
		{
			if (*over)
				Tell(call.client, number, "error", over);
			call.quiet = CServicePacer::Clock::now();
		}
	}
	for (auto it = m_Announcements.begin(); it != m_Announcements.end(); )
	{
		const char *over = SendDue(it->second.talk);
		it = over ? EndAnnouncement(it, over) : std::next(it);
	}
}

CServiceProtocol::Calls::iterator CServiceProtocol::EndCall(Calls::iterator it, const char *reason)
{
	SCall &call = it->second;
	if (call.in)
		g_Private.Cut(call.code, "cut: the service has ended the call", call.in);
	if (call.talk.out)
		EndTalk(call.talk);
	Tell(call.client, call.number, "call_end", reason);
	g_Reflector.GetClients();
	call.client->EndCall(call.pair);
	g_Reflector.ReleaseClients();
	return m_Calls.erase(it);
}

// the calls that are over by themselves, looked at once a second
void CServiceProtocol::CheckCalls(void)
{
	const auto now = CServicePacer::Clock::now();
	if (m_Calls.empty() || now - m_Checked < std::chrono::seconds(1))
		return;
	m_Checked = now;
	std::set<uint32_t> places;
	for (const auto &client : *g_Reflector.GetClients())
		places.insert(client->GetId());
	g_Reflector.ReleaseClients();
	for (auto it = m_Calls.begin(); it != m_Calls.end(); )
	{
		const auto &call = it->second;
		const char *reason = !places.count(call.place) ? "gone" :
			!call.in && !call.talk.out && now - call.quiet >= kCallQuiet ? "timeout" : nullptr;
		it = reason ? EndCall(it, reason) : std::next(it);
	}
}

// a program is gone, OnGone has cut its calls. It stays a client as long as one of its own runs
// (CClients::RemoveClient)
void CServiceProtocol::EndCallsOf(const Client &client)
{
	for (auto it = m_Calls.begin(); it != m_Calls.end(); )
		it = it->second.client == client ? EndCall(it, "gone") : std::next(it);
	for (auto it = m_Announcements.begin(); it != m_Announcements.end(); )
		it = it->second.client == client ? EndAnnouncement(it, "gone") : std::next(it);
	for (auto it = m_Streams.begin(); it != m_Streams.end(); )
		it = it->second->GetOwnerClient() == client ? CloseStreamAt(it) : std::next(it);
	g_Reflector.GetClients()->RemoveClient(client);
	g_Reflector.ReleaseClients();
}

void CServiceProtocol::StationAnswered(uint64_t pair)
{
	if (!m_Running)
		return;
	Do([this, pair] {
		for (auto &[number, call] : m_Calls)
			if (call.pair == pair && call.open)
			{
				call.open = false;
				g_Services.Send(call.client->GetLogin(), { { "type", "call_state" }, { "call", number }, { "state", "answered" } });
			}
	});
}

void CServiceProtocol::StationHungUp(uint64_t pair)
{
	if (!m_Running)
		return;
	Do([this, pair] {
		for (auto it = m_Calls.begin(); it != m_Calls.end(); )
			it = it->second.pair == pair ? EndCall(it, "hangup") : std::next(it);
	});
}

void CServiceProtocol::StopService(const std::string &id)
{
	Do([this, id] {
		for (auto it = m_Calls.begin(); it != m_Calls.end(); )
			it = it->second.client->GetService().id == id ? EndCall(it, "operator") : std::next(it);
		bool sent = false;
		for (auto it = m_Announcements.begin(); it != m_Announcements.end(); )
		{
			const bool its = it->second.client->GetService().id == id;
			sent |= its;
			it = its ? EndAnnouncement(it, "operator") : std::next(it);
		}
		if (sent)
			return;
		// between two pieces of one: the program must not go on
		g_Reflector.GetClients();
		const auto it = m_Clients.find(id);
		if (it != m_Clients.end() && it->second->GetService().announce)
			g_Services.Send(it->second->GetLogin(), { { "type", "announce_state" }, { "call", 0 }, { "state", "ended" }, { "reason", "operator" } });
		g_Reflector.ReleaseClients();
	});
}

////////////////////////////////////////////////////////////////////////////////////////
// modules: this protocol's thread

void CServiceProtocol::StartAnnouncement(const Client &client, const nlohmann::json &ref, char module, bool analog)
{
	const auto &service = client->GetService();
	const auto answer = [&](const char *state) {
		auto m = ServiceAnswer("announce_state", ref);
		m["module"] = std::string(1, module);
		m["state"] = state;
		return m;
	};
	// one at a time, it is one station
	const bool sends = std::any_of(m_Announcements.begin(), m_Announcements.end(), [&](const auto &a) { return a.second.client == client; });
	const auto refused = [&](const std::string &why) { g_Services.Report(client->GetLogin(), std::string("announcement on module ") + module + " refused: " + why); };
	if (sends || m_Busy.count(module))
	{
		refused(sends ? "busy, its last one still runs" : "busy, a station talks or did in the last " + std::to_string(kModuleQuiet.count()) + " s");
		g_Services.Send(client->GetLogin(), answer("busy"));
		return;
	}
	CCallsign my;
	my.SetCallsign(service.callsign, false);
	my.SetDmrid(DmridOf(service), false);
	std::string wrong;
	if (!g_GateKeeper.MayTransmit(my, client->GetIp(), EProtocol::service))
		wrong = service.callsign + " may not transmit (whitelist or blacklist)";
	else if (g_TCServer.GetFD(module) < 0)
		wrong = std::string("no transcoder on module ") + module;
	if (!wrong.empty())
	{
		g_Services.Send(client->GetLogin(), ServiceError(ref, wrong));
		return;
	}
	// its last one, on another module, may still be on its way through tcd
	for (auto it = m_Streams.begin(); it != m_Streams.end(); )
		it = !it->second->IsPrivate() && it->second->GetOwnerClient() == client ? CloseStreamAt(it) : std::next(it);

	const uint16_t streamId = FreeStreamId([this] { return uint16_t(0x5E00 | m_StreamCounter++); });
	CCallsign rpt2(m_ReflectorCallsign);
	rpt2.SetCSModule(module);
	auto header = std::unique_ptr<CDvHeaderPacket>(new CDvHeaderPacket(my, CCallsign("CQCQCQ"), client->GetCallsign(), rpt2, streamId, true));
	const bool there = g_Reflector.GetClients()->IsClient(client);
	const auto stream = there ? g_Reflector.OpenStream(header, client) : nullptr;
	g_Reflector.ReleaseClients();
	if (!stream)
	{
		// a station was faster, or the program is gone
		if (there)
			refused("busy, the module did not open");
		g_Services.Send(client->GetLogin(), answer("busy"));
		return;
	}
	g_Reflector.GetUsers()->Hearing(my, client->GetCallsign(), rpt2, client->GetProtocolName());
	g_Reflector.ReleaseUsers();
	m_Streams[streamId] = stream;
	const uint32_t number = ++m_LastCall;
	auto &talk = m_Announcements.emplace(number, SAnnouncement { number, client, module }).first->second.talk;
	talk.out = streamId;
	talk.codec = analog ? ECodecType::usrp : ECodecType::pcm;
	talk.pacer.Start(CServicePacer::Clock::now());
	auto m = answer("up");
	m["call"] = number;
	g_Services.Send(client->GetLogin(), m);
}

CServiceProtocol::Announcements::iterator CServiceProtocol::EndAnnouncement(Announcements::iterator it, const std::string &reason)
{
	auto &a = it->second;
	if (a.talk.out)
		EndTalk(a.talk);
	nlohmann::json m = { { "type", "announce_state" }, { "call", a.number }, { "module", std::string(1, a.module) }, { "state", "ended" } };
	if (!reason.empty())
	{
		m["reason"] = reason;
		g_Services.Report(a.client->GetLogin(), std::string("announcement on module ") + a.module + " ended early: " + reason);
	}
	g_Services.Send(a.client->GetLogin(), m);
	return m_Announcements.erase(it);
}

// a transmission for the programs that listen
void CServiceProtocol::HandleModulePacket(const CPacket &packet)
{
	const char module = packet.GetPacketModule();
	const uint16_t streamId = packet.GetStreamId();
	if (packet.IsDvHeader())
	{
		const auto &my = static_cast<const CDvHeaderPacket &>(packet).GetMyCallsign();
		const auto stream = g_Reflector.GetStream(module);
		const auto owner = stream ? stream->GetOwnerClient() : nullptr;	// none: the echo
		nlohmann::json start = { { "type", "module_start" }, { "module", std::string(1, module) } };
		if (!CUsers::IsHidden(my, module))
		{
			std::string mode = owner ? owner->GetProtocolName() : "";
			if (owner && EProtocol::ysf == owner->GetProtocol())
				mode += ECodecType::p25 == packet.GetCodecIn() ? " VW" : " DN";
			std::string cs = my.GetCS();
			cs.erase(cs.find_last_not_of(' ') + 1);	// it pads to 8
			start["from"] = { { "callsign", cs }, { "mode", mode } };
		}
		auto &heard = m_Heard[module];
		heard = { streamId, {} };
		g_Reflector.GetClients();
		for (const auto &[id, client] : m_Clients)
			if (client->IsLinkedTo(module) && client != owner)
				heard.to.emplace_back(client->GetLogin(), ++m_LastCall);
		g_Reflector.ReleaseClients();
		for (const auto &[login, number] : heard.to)
		{
			start["stream"] = number;
			g_Services.Send(login, start);
		}
		return;
	}
	const auto it = m_Heard.find(module);
	if (it == m_Heard.end() || it->second.streamId != streamId)
		return;		// it began before a program listened
	int16_t pcm[kServiceSamples];
	memcpy(pcm, static_cast<const CDvFramePacket &>(packet).GetCodecData(ECodecType::usrp), sizeof(pcm));
	for (const auto &[login, number] : it->second.to)
	{
		g_Services.SendAudio(login, number, pcm);
		if (packet.IsLastPacket())
			g_Services.Send(login, { { "type", "module_end" }, { "module", std::string(1, module) }, { "stream", number } });
	}
	if (packet.IsLastPacket())
		m_Heard.erase(it);
}

void CServiceProtocol::ModuleTalks(char module, bool talks)
{
	if (m_Running)
		Do([this, module, talks] { SetModule(module, talks); });
}

void CServiceProtocol::SetModule(char module, bool talks)
{
	if (talks && !m_Busy.count(module))
		TellModule(module, false);
	m_Busy[module] = talks ? CServicePacer::Clock::time_point::max() : CServicePacer::Clock::now() + kModuleQuiet;
}

void CServiceProtocol::CheckModules(void)
{
	const auto now = CServicePacer::Clock::now();
	for (auto it = m_Busy.begin(); it != m_Busy.end(); )
	{
		if (now < it->second)
		{
			++it;
			continue;
		}
		const char module = it->first;
		it = m_Busy.erase(it);
		TellModule(module, true);
	}
}

void CServiceProtocol::TellModule(char module, bool free)
{
	g_Reflector.GetClients();
	for (const auto &[id, client] : m_Clients)
		if (client->GetService().announce && std::string::npos != client->GetService().modules.find(module))
			g_Services.Send(client->GetLogin(), ModuleFree(module, free));
	g_Reflector.ReleaseClients();
}
