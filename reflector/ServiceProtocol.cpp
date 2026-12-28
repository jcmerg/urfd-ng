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
}

// until the next audio of a program is due, or a stream that is over can close
int CServiceProtocol::WaitTime(void) const
{
	auto wait = std::chrono::milliseconds(m_Streams.empty() ? 1000 : PROTOCOL_TICK);
	const auto now = CServicePacer::Clock::now();
	for (const auto &[number, call] : m_Calls)
		if (call.out)
			wait = std::min(wait, std::max(std::chrono::milliseconds(0), std::chrono::ceil<std::chrono::milliseconds>(call.pacer.Due() - now)));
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

void CServiceProtocol::OnHello(const SService &service, uint32_t login)
{
	if (service.access)
		g_Access.OnService(login);
	if (service.credentials)
		g_Credentials.OnService(login);
	if (!service.text && !service.voice)
		return;
	CCallsign cs;
	cs.SetM17(service.name);
	// a service needs no name: no two equal clients (CClients::AddClient)
	cs.SetDmrid(service.numbers.front(), false);
	const auto client = std::make_shared<CServiceClient>(service, login, cs);
	g_Reflector.GetClients()->AddClient(client);
	m_Clients[service.id] = client;
	g_Reflector.ReleaseClients();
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
			call->pacer.End();
		else
			EndCall(m_Calls.find(number), type == "reject" ? "rejected" : "hangup");
	});
}

void CServiceProtocol::OnAudio(const SService &service, uint32_t, uint32_t number, const int16_t *pcm)
{
	if (!service.voice)
		return;
	CServicePacer::Frame frame;
	std::copy(pcm, pcm + frame.size(), frame.begin());
	Do([this, client = m_Clients.at(service.id), number, frame]
	{
		// outside a talk it goes nowhere: a station that began to talk has ended one while the
		// program did not know yet
		SCall *call = FindCall(client, number);
		if (call && call->out && CServicePacer::EAdd::full == call->pacer.Add(frame))
			Tell(*call, "error", "too fast");
	});
}

////////////////////////////////////////////////////////////////////////////////////////
// calls: this protocol's thread

void CServiceProtocol::Tell(const SCall &call, const char *type, const std::string &reason)
{
	nlohmann::json m = { { "type", type }, { "call", call.number } };
	if (!reason.empty())
		m["reason"] = reason;
	g_Services.Send(call.client->GetLogin(), m);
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
		if (call->out)
			EndTalk(*call);
		if (call->in)
			Tell(*call, "talk_end");
		call->service = route->to;
		call->station = route->from;
		call->place = route->source->GetId();
		Tell(*call, "talk_start");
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
				Tell(call, "talk_end");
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
		Tell(call, "error", "busy");
		return;
	}
	if (call.out)
	{
		call.pacer.GoOn();	// its last one still goes out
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
		Tell(call, "error", dropped);
		return;
	}
	m_Streams[streamId] = stream;
	if (const auto route = g_Private.GetRoute(stream->GetModule(), streamId))
		call.place = route->target->GetId();
	call.out = streamId;
	call.pacer.Start(CServicePacer::Clock::now());
}

// its last frame; CheckStreamsTimeout closes the stream once that is out
void CServiceProtocol::EndTalk(SCall &call)
{
	const auto it = m_Streams.find(call.out);
	if (it != m_Streams.end())
	{
		const int16_t silence[kServiceSamples] = {};
		auto frame = std::unique_ptr<CPacket>(new CDvFramePacket(silence, call.out, true));
		frame->SetPacketModule(it->second->GetModule());
		it->second->Push(std::move(frame));
	}
	call.out = 0;
	call.quiet = CServicePacer::Clock::now();
}

// what is due of the programs' audio
void CServiceProtocol::SendAudio(void)
{
	const auto now = CServicePacer::Clock::now();
	for (auto &[number, call] : m_Calls)
	{
		if (!call.out)
			continue;
		const auto it = m_Streams.find(call.out);
		if (it == m_Streams.end() || it->second->IsCut() || it->second->IsOverMaxTx())
		{
			// CheckStreamsTimeout ends it
			Tell(call, "error", it != m_Streams.end() && it->second->IsOverMaxTx() ? "maxtx" : "cut");
			call.out = 0;
			call.quiet = now;
			continue;
		}
		CServicePacer::Frame pcm;
		auto next = call.pacer.Next(now, pcm);
		for ( ; CServicePacer::ENext::frame == next; next = call.pacer.Next(now, pcm))
		{
			auto frame = std::unique_ptr<CPacket>(new CDvFramePacket(pcm.data(), call.out, false));
			frame->SetPacketModule(it->second->GetModule());
			it->second->Push(std::move(frame));
		}
		if (CServicePacer::ENext::over == next)
		{
			if (!call.pacer.IsEnding())
				Tell(call, "error", "no audio");
			EndTalk(call);
		}
	}
}

CServiceProtocol::Calls::iterator CServiceProtocol::EndCall(Calls::iterator it, const char *reason)
{
	SCall &call = it->second;
	if (call.in)
		g_Private.Cut(call.code, "cut: the service has ended the call", call.in);
	if (call.out)
		EndTalk(call);
	Tell(call, "call_end", reason);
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
			!call.in && !call.out && now - call.quiet >= kCallQuiet ? "timeout" : nullptr;
		it = reason ? EndCall(it, reason) : std::next(it);
	}
}

// a program is gone, OnGone has cut its calls. It stays a client as long as one of its own runs
// (CClients::RemoveClient)
void CServiceProtocol::EndCallsOf(const Client &client)
{
	for (auto it = m_Calls.begin(); it != m_Calls.end(); )
		it = it->second.client == client ? EndCall(it, "gone") : std::next(it);
	for (auto it = m_Streams.begin(); it != m_Streams.end(); )
		it = it->second->GetOwnerClient() == client ? CloseStreamAt(it) : std::next(it);
	g_Reflector.GetClients()->RemoveClient(client);
	g_Reflector.ReleaseClients();
}
