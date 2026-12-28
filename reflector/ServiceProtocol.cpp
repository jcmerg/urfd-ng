// ServiceProtocol -- texts between the stations and the operator's programs
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <algorithm>

#include "Global.h"
#include "Plugins.h"
#include "ServiceProtocol.h"

////////////////////////////////////////////////////////////////////////////////////////
// start, reload

bool CServiceProtocol::Initialize(const char *, const EProtocol ptype, const uint16_t, const bool, const bool)
{
	m_ProtocolType = ptype;
	// no program connects before the protocols are there, and the hub stops before they go
	g_Services.SetHandler("hello", [this](const SService &s, const nlohmann::json &) { OnHello(s); });
	g_Services.SetHandler("send_text", [this](const SService &s, const nlohmann::json &m) { OnSendText(s, m); });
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
	Wait(-1, -1, 1000, ready4, ready6);	// what there is to do wakes it
	SendTexts();
	HandleTexts();
}

////////////////////////////////////////////////////////////////////////////////////////
// the programs

void CServiceProtocol::OnHello(const SService &service)
{
	if (!service.text && !service.voice)
		return;
	CCallsign cs;
	cs.SetM17(service.name);
	// a service needs no name: no two equal clients (CClients::AddClient)
	cs.SetDmrid(service.numbers.front(), false);
	const auto client = std::make_shared<CServiceClient>(service, cs);
	g_Reflector.GetClients()->AddClient(client);
	m_Clients[service.id] = client;
	g_Reflector.ReleaseClients();
}

void CServiceProtocol::OnGone(const SService &service)
{
	const auto it = m_Clients.find(service.id);
	if (it == m_Clients.end())
		return;
	it->second->SetGone();
	g_Reflector.GetClients()->RemoveClient(it->second);
	m_Clients.erase(it);
	g_Reflector.ReleaseClients();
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

static std::string Via(const CClient &client)
{
	const EProtocol p = client.GetProtocol();
	if (client.IsLink())
		return "link";
	if (IsPluginProtocol(p))
		return g_Plugins.GetName(p);
	return EProtocol::m17 == p ? "m17" : "hotspot";
}

void CServiceProtocol::DeliverText(const SPrivateText &text)
{
	const auto &r = *text.route;
	const auto &client = static_cast<const CServiceClient &>(*r.target);
	const uint32_t id = r.fromCs.GetDmrid();
	const nlohmann::json from = {
		{ "id", id },
		{ "call", r.from.dmrid ? CPrivateCalls::StationName(r.fromCs) : r.from.callsign },
		{ "mode", r.from.dmrid ? "DMR" : "M17" },
		{ "via", Via(*r.source) },
		{ "auth", r.source->GetAuth(id) } };
	const std::string &service = client.GetService().id;
	if (client.IsGone() || !g_Services.Send(service, { { "type", "text" }, { "to", StationJson(r.to) }, { "from", from }, { "text", text.utf8 } }))
		text.Drop("not reachable: service " + service + " is not connected");
	else
		text.Deliver("delivered");
}

////////////////////////////////////////////////////////////////////////////////////////
// texts from a program

// a message on a request of the program, with its ref when it had one
static nlohmann::json Answer(const char *type, const nlohmann::json &ref)
{
	nlohmann::json m = { { "type", type } };
	if (!ref.is_null())
		m["ref"] = ref;
	return m;
}

void CServiceProtocol::OnSendText(const SService &service, const nlohmann::json &message)
{
	SOut out;
	out.ref = message.value("ref", nlohmann::json());
	std::string wrong;
	if (!service.text)
		wrong = "not allowed (Allow = text)";
	else if (!m_Rates[service.id].Take(service.rate, std::chrono::steady_clock::now()))
		wrong = "rate";
	else
		wrong = ParseSendText(message, service, out.text);
	if (!wrong.empty())
	{
		auto error = Answer("error", out.ref);
		error["reason"] = wrong;
		g_Services.Send(service.id, error);
		return;
	}
	out.client = m_Clients.at(service.id);
	{
		std::lock_guard<std::mutex> lock(m_OutMutex);
		m_Out.push_back(std::move(out));
	}
	Wake();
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

void CServiceProtocol::SendTexts(void)
{
	std::vector<SOut> texts;
	{
		std::lock_guard<std::mutex> lock(m_OutMutex);
		texts.swap(m_Out);
	}
	for (const auto &t : texts)
	{
		SPrivateText text;
		text.log = { "Private message", t.client->GetProtocolName(), t.text.from, t.text.to };
		text.log.SetCharacters(t.text.text);
		text.utf8 = t.text.text;
		text.result = [client = t.client, ref = t.ref](ETextResult result, const std::string &reason)
		{
			if (client->IsGone())
				return;
			auto m = Answer("text_result", ref);
			m["result"] = ResultName(result);
			if (!reason.empty())
				m["reason"] = reason;
			g_Services.Send(client->GetService().id, m);
		};
		g_Reflector.GetClients();
		text.route = g_Private.FindMessageTarget(text.log, t.text.from, t.text.to, t.client, 0);
		g_Reflector.ReleaseClients();
		if (!text.route)
			text.result(ETextResult::failed, text.log.dropped);	// it is logged
		else if (!text.route->protocol->PushText(text))
			text.Drop("too many messages wait");
	}
}
