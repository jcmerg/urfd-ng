// Access -- who may listen and talk
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <algorithm>
#include <iostream>
#include <sstream>
#include <vector>

#include "Global.h"
#include "Notifier.h"
#include "ProtocolNames.h"
#include "RejectLog.h"
#include "ThreadName.h"

// the one name of a protocol, where it has several
static std::string ModeOf(EProtocol p)
{
	for (const auto &[name, protocol] : ProtocolNames())
		if (protocol == p)
			return name;
	return "";
}

static std::string ModulesOf(const CClient &client)
{
	std::string modules;
	for (const char m : g_Reflector.GetModules())
		if (client.IsLinkedTo(m))
			modules += m;
	return modules;
}

static CAccess::EAnswer AnswerOf(EAccess a)
{
	return EAccess::yes == a ? CAccess::EAnswer::yes : CAccess::EAnswer::no;
}

// whether the ID of a station comes from the station, else it is one of its callsign's. A P25
// gateway links with a callsign, its radios talk with their IDs
static bool SendsDmrid(EProtocol p, bool talk)
{
	return EProtocol::dmrmmdvm == p || EProtocol::dmrplus == p || IsPluginProtocol(p) || (EProtocol::p25 == p && talk);
}

////////////////////////////////////////////////////////////////////////////////////////
// start, stop, reload

bool CAccess::Start(void)
{
	Load();
	if (m_Enabled)
		m_Future = std::async(std::launch::async, &CAccess::Thread, this);
	return false;
}

void CAccess::Stop(void)
{
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Stop = true;
	}
	m_Wake.notify_all();
	if (m_Future.valid())
		m_Future.get();
}

void CAccess::Reload(void)
{
	const bool was = m_Enabled;
	Load();
	if (!m_Enabled && !was)
		return;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Changed = true;
	}
	if (!m_Future.valid())
		m_Future = std::async(std::launch::async, &CAccess::Thread, this);
}

void CAccess::Load(void)
{
	if (!g_Configure.GetBoolean(g_Keys.access.enable))
	{
		if (m_Enabled)
			std::cout << "Access: off" << std::endl;
		m_Enabled = false;
		return;
	}
	auto set = std::make_shared<SRules>();
	const auto fallback = g_Configure.GetString(g_Keys.access.fallback);
	set->listen = ("deny" == fallback) ? EAccess::no : EAccess::yes;
	set->talk = ("allow" == fallback) ? EAccess::yes : EAccess::no;
	std::istringstream lines(g_Configure.GetString(g_Keys.access.rules));
	std::string line, err;
	while (std::getline(lines, line))
	{
		SAccessRule rule;
		if (!ParseAccessRule(line, rule, err))	// ReadData has checked them
			continue;
		if (rule.mode != "*")
			rule.mode = ModeOf(FindProtocolName(rule.mode));
		set->rules.Add(rule);
		for (const auto t : { rule.from, rule.until })
			if (t)
				set->changes.push_back(t);
	}
	std::sort(set->changes.begin(), set->changes.end());
	set->read = std::time(nullptr);
	std::cout << "Access: " << set->rules.Size() << " rules from urfd.ini, Default = " << fallback << std::endl;
	std::atomic_store(&m_Rules, std::shared_ptr<const SRules>(set));
	m_Enabled = true;
}

CAccess::SStatus CAccess::GetStatus(void) const
{
	const auto set = Rules();
	const bool on = m_Enabled && set;
	return { on, "ini", on, on ? set->rules.Size() : 0, on ? set->read : 0 };
}

////////////////////////////////////////////////////////////////////////////////////////
// the answers

EAccess CAccess::Find(const CCallsign &callsign, EProtocol protocol, char module, bool talk) const
{
	const auto set = Rules();
	if (!m_Enabled || !set)
		return EAccess::yes;
	SAccessWho who { SendsDmrid(protocol, talk) ? callsign.GetDmrid() : 0, callsign.GetBase() };
	UCallsign key = callsign.GetKey();
	const auto mode = ModeOf(protocol);
	g_LDid.Lock();
	// the half that the protocol does not tell
	if (!who.dmrid && !who.callsign.empty())
	{
		who.dmrid = g_LDid.FindDmrid(key);
		who.guessed = true;
	}
	else if (who.dmrid && who.callsign.empty())
	{
		if (const auto *found = g_LDid.FindCallsign(who.dmrid))
		{
			key = *found;
			who.callsign = CCallsign(key).GetBase();
		}
	}
	// a callsign may have several IDs, the database gives one of them
	const auto *rule = set->rules.Find(who, mode, module, std::time(nullptr), [&key](uint32_t id)
	{
		const auto *found = g_LDid.FindCallsign(id);
		return found && found->l == key.l;
	});
	g_LDid.Unlock();
	if (rule)
		return talk ? rule->talk : rule->listen;
	return talk ? set->talk : set->listen;
}

CAccess::EAnswer CAccess::MayListen(const CCallsign &callsign, EProtocol protocol, char module, const CIp &ip, bool report)
{
	if (!m_Enabled)
		return EAnswer::yes;
	const auto answer = AnswerOf(Find(callsign, protocol, module, false));
	if (report && EAnswer::no == answer && RejectLog(("Access: links to module " + std::string(1, module)).c_str(), ip.GetAddress()))
		std::cout << "Access: " << callsign << " @ " << ip << " may not listen on module " << module << " using protocol " << g_GateKeeper.ProtocolName(protocol) << std::endl;
	return answer;
}

CAccess::EAnswer CAccess::MayTalk(const CCallsign &callsign, EProtocol protocol, char module, const CIp &)
{
	return m_Enabled ? AnswerOf(Find(callsign, protocol, module, true)) : EAnswer::yes;
}

CAccess::EAnswer CAccess::MayTalk(const CCallsign &callsign, const CClient &client, char module)
{
	if (!m_Enabled || client.IsPeer() || client.IsLink())
		return EAnswer::yes;
	if (module != '-')
	{
		const auto listen = MayListen(client.GetCallsign(), client.GetProtocol(), module, client.GetIp(), false);
		if (EAnswer::yes != listen)
			return listen;
	}
	return MayTalk(callsign, client.GetProtocol(), module, client.GetIp());
}

////////////////////////////////////////////////////////////////////////////////////////
// changes

void CAccess::Thread(void)
{
	SetThreadName("urfd-access");
	std::time_t checked = std::time(nullptr);
	unsigned loads = 0;	// of the DMR ID database, at the last look
	std::unique_lock<std::mutex> lock(m_Mutex);
	while (!m_Wake.wait_for(lock, std::chrono::seconds(1), [this] { return m_Stop; }))
	{
		const std::time_t now = std::time(nullptr);
		const auto set = Rules();
		// a from or until since the last look; a clock set back may undo one
		const auto next = std::upper_bound(set->changes.begin(), set->changes.end(), checked);
		const bool passed = m_Enabled && ((next != set->changes.end() && *next <= now) || now < checked);
		checked = now;
		// other IDs and callsigns belong together
		const unsigned l = g_LDid.GetLoads();
		const bool loaded = m_Enabled && set->rules.Size() && l != loads;
		loads = l;
		if (!m_Changed && !passed && !loaded)
			continue;
		m_Changed = false;
		lock.unlock();
		Recheck();
		lock.lock();
	}
}

void CAccess::Recheck(void)
{
	// the clients, one at a time: the rules may be many, and everybody waits for the lock
	std::vector<std::shared_ptr<CClient>> clients;
	{
		CClients *all = g_Reflector.GetClients();
		clients.assign(all->begin(), all->end());
		g_Reflector.ReleaseClients();
	}
	for (const auto &client : clients)
	{
		g_Reflector.GetClients();
		const auto before = ModulesOf(*client);
		if (client->CheckAccess())
		{
			std::string lost;
			for (const char m : before)
				if (!client->IsLinkedTo(m))
					lost += m;
			if (!lost.empty())
				std::cout << "Access: " << client->GetCallsign() << " @ " << client->GetIp() << " may no longer listen on " << lost << std::endl;
			CNotifierManager::Instance().Dispatch("client_updated", [&]() -> nlohmann::json { return NodeJson(*client); });
		}
		g_Reflector.ReleaseClients();
	}

	// the transmissions; their protocols end them (CProtocol::CheckStreamsTimeout)
	for (const char module : g_Reflector.GetModules())
	{
		const auto stream = g_Reflector.GetStream(module);
		// with the clients locked it does not close, and none opens
		g_Reflector.GetClients();
		const auto owner = stream ? stream->GetOwnerClient() : nullptr;
		if (owner && stream->IsOpen() && EAnswer::no == MayTalk(stream->GetUserCallsign(), *owner, module))
			stream->Cut();
		g_Reflector.ReleaseClients();
	}
	g_Private.CheckAccess();
}
