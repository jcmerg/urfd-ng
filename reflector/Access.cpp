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
	if ((m_Enabled || was) && !m_Future.valid())
		m_Future = std::async(std::launch::async, &CAccess::Thread, this);
}

// whether both have the same table
static bool SameDatabase(const SCredConfig &a, const SCredConfig &b)
{
	return a.backend == b.backend && a.path == b.path && a.host == b.host && a.port == b.port && a.database == b.database && a.table == b.table;
}

void CAccess::Load(void)
{
	const auto &k = g_Keys.access;
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Changed = true;
	m_Loads++;
	SCredConfig db;
	db.backend = "ini";
	if (g_Configure.GetBoolean(k.enable))
	{
		db.backend = g_Configure.GetString(k.backend);
		db.path = g_Configure.GetString(k.path);
		db.host = g_Configure.GetString(k.host);
		db.port = g_Configure.GetUnsigned(k.port);
		db.database = g_Configure.GetString(k.database);
		db.user = g_Configure.GetString(k.user);
		db.password = g_Configure.GetString(k.password);
		db.table = g_Configure.GetString(k.table);
		db.timeout = g_Configure.GetUnsigned(k.timeout);
	}
	// the rows read stay until the database, also another one, has been read again
	if (!SameDatabase(db, m_Db))
	{
		m_Known = m_Connected = false;
		m_Read = 0;
	}
	m_Db = db;
	m_Failed = false;
	m_ReadAt = std::chrono::steady_clock::now();
	if ("ini" == db.backend)
	{
		m_Rows.clear();
		m_DbRules.clear();
		m_Bad.clear();
	}
	if (!g_Configure.GetBoolean(k.enable))
	{
		if (m_Enabled)
			std::cout << "Access: off" << std::endl;
		m_Enabled = false;
		return;
	}
	m_Refresh = g_Configure.GetUnsigned(k.refresh);
	m_Default = g_Configure.GetString(k.fallback);
	m_IniRules.clear();
	std::istringstream lines(g_Configure.GetString(k.rules));
	std::string line, err;
	while (std::getline(lines, line))
	{
		SAccessRule rule;
		if (!ParseAccessRule(line, rule, err))	// ReadData has checked them
			continue;
		if (rule.mode != "*")
			rule.mode = ModeOf(FindProtocolName(rule.mode));
		m_IniRules.push_back(rule);
	}
	if ("ini" == db.backend)
		m_Read = std::time(nullptr);
	std::cout << "Access: " << m_IniRules.size() << " rules from urfd.ini, Default = " << m_Default << std::endl;
	Publish();
}

void CAccess::Publish(void)
{
	auto set = std::make_shared<SRules>();
	set->listen = ("deny" == m_Default) ? EAccess::no : EAccess::yes;
	set->talk = ("allow" == m_Default) ? EAccess::yes : EAccess::no;
	for (const auto *rules : { &m_IniRules, &m_DbRules })
		for (const auto &rule : *rules)
		{
			set->rules.Add(rule);
			for (const auto t : { rule.from, rule.until })
				if (t)
					set->changes.push_back(t);
		}
	std::sort(set->changes.begin(), set->changes.end());
	std::atomic_store(&m_Rules, std::shared_ptr<const SRules>(set));
	m_Enabled = true;
}

CAccess::SStatus CAccess::GetStatus(void) const
{
	const auto set = Rules();
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (!m_Enabled || !set)
		return { false, "ini", false, 0, 0 };
	return { true, m_Db.backend, "ini" == m_Db.backend || m_Connected, set->rules.Size(), m_Read };
}

////////////////////////////////////////////////////////////////////////////////////////
// the database

void CAccess::ReadDatabase(std::unique_lock<std::mutex> &lock)
{
	const unsigned loads = m_Loads;
	SCredConfig db = m_Db;
	// a file that was taken away and a table that was dropped are errors, not an empty set of rules
	db.create = !m_Known;
	m_ReadAt = std::chrono::steady_clock::now() + std::chrono::seconds(m_Refresh);
	lock.unlock();

	auto backend = NewCredentialBackend(db);	// ReadData has checked that this build has it
	std::vector<SAccessRow> rows;
	std::string err, createErr;
	const auto stopped = [this] { std::lock_guard<std::mutex> l(m_Mutex); return m_Stop; };
	bool ok = backend->Connect(err);
	if (ok && db.create && !stopped() && !backend->CreateAccessTable(createErr))
		createErr = " (cannot create the table: " + createErr + ")";	// may be there all the same
	if (ok && !stopped())
		ok = backend->ListAccess(rows, err);
	const std::string name = backend->Name();
	backend.reset();

	lock.lock();
	if (m_Stop || loads != m_Loads)
		return;
	m_Connected = ok;
	if (!ok)
	{
		if (!m_Failed)
			std::cerr << "Access: cannot read " << db.table << " from " << name << ": " << err << createErr << "; "
			          << (m_DbRules.empty() ? "only the rules of urfd.ini and Default count" : "the rules read last stay") << ", next try in " << m_Refresh << " s" << std::endl;
		m_Failed = true;
		return;
	}
	const bool first = !m_Known;
	m_Known = true;
	m_Read = std::time(nullptr);
	if (first || m_Failed || !(rows == m_Rows))
	{
		m_Failed = false;
		TakeRows(std::move(rows));
		std::cout << "Access: " << m_DbRules.size() << " rules from " << db.table << " (" << name << ")" << std::endl;
	}
}

// with m_Mutex held
void CAccess::TakeRows(std::vector<SAccessRow> &&rows)
{
	std::set<std::string> bad;
	m_Rows = std::move(rows);
	m_DbRules.clear();
	const size_t count = std::min(m_Rows.size(), kMaxAccessRows);
	if (m_Rows.size() > count)
		bad.insert("more than " + std::to_string(kMaxAccessRows) + " rows, only the first " + std::to_string(kMaxAccessRows) + " count");
	for (size_t i = 0; i < count; i++)
	{
		SAccessRule rule;
		std::string err;
		if (ParseAccessRow(m_Rows[i], rule, err))
		{
			const auto protocol = FindProtocolName(rule.mode);
			if (EAccess::ask == rule.listen || EAccess::ask == rule.talk)
				err = "ask needs Service";
			else if (rule.mode != "*" && EProtocol::none == protocol)
				err = "unknown protocol " + rule.mode;
			else if (rule.mode != "*")
				rule.mode = ModeOf(protocol);
		}
		if (err.empty())
			m_DbRules.push_back(rule);
		else
			bad.insert("row " + m_Rows[i].id + " left out: " + err);
	}
	for (const auto &what : bad)
		if (!m_Bad.count(what))
			std::cerr << "Access: " << m_Db.table << ": " << what << std::endl;
	m_Bad.swap(bad);
	Publish();
	m_Changed = true;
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
	if (!m_Enabled || client.IsPeer() || client.IsLink() || EProtocol::service == client.GetProtocol())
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
	for (;;)
	{
		// after the look at the clients: the rules of a reload do not wait for the database
		if (m_Db.backend != "ini" && std::chrono::steady_clock::now() >= m_ReadAt)
			ReadDatabase(lock);
		if (m_Wake.wait_for(lock, std::chrono::seconds(1), [this] { return m_Stop; }))
			return;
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
