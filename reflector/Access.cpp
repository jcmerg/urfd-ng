// Access -- who may listen and talk
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <algorithm>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <random>
#include <sstream>
#include <vector>

#include "DMRMMDVMProtocol.h"
#include "Global.h"
#include "Notifier.h"
#include "ProtocolNames.h"
#include "RejectLog.h"
#include "ServiceProtocol.h"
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
	g_Services.SetHandler("access_result", [this](const SService &s, uint32_t login, const nlohmann::json &m) { OnResult(s, login, m); });
	g_Services.SetHandler("revoke", [this](const SService &s, uint32_t login, const nlohmann::json &m) { OnRevoke(s, login, m); });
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
	SaveLogins();	// of the last second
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

// the protocols of a rule by the names that ModeOf gives; the one there is not, or an empty string
static std::string NameModes(SAccessRule &rule)
{
	if (rule.mode == "*")
		return "";
	std::string names;
	for (const auto &name : SplitProtocolList(rule.mode))
	{
		const auto protocol = FindProtocolName(name);
		if (EProtocol::none == protocol)
			return name;
		names += (names.empty() ? "" : ",") + ModeOf(protocol);
	}
	rule.mode = names;
	return "";
}

void CAccess::Load(void)
{
	const auto &k = g_Keys.access;
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Changed = true;
	m_Loads++;
	SCredConfig db;
	db.backend = "ini";
	const bool enabled = g_Configure.GetBoolean(k.enable);
	const std::string service = enabled ? g_Configure.GetString(k.service) : "";
	const bool otherService = service != m_Service;
	m_Api = enabled && "api" == g_Configure.GetString(k.backend);
	m_Service = service;
	{
		std::lock_guard<std::mutex> ask(m_AskMutex);
		const std::string fallback = g_Configure.GetString(k.ontimeout);
		m_Answers.SetPolicy(std::chrono::milliseconds(g_Configure.GetUnsigned(k.asktimeout)),
			"allow" == fallback ? CAccessAnswers::EFallback::allow : "deny" == fallback ? CAccessAnswers::EFallback::deny : CAccessAnswers::EFallback::last);
		if (otherService)
			m_Answers.Clear();
	}
	if (enabled && !m_Api)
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
	if (otherService)
		m_Rows.clear();	// read anew: ask may be right now, or no more
	m_Db = db;
	m_Failed = false;
	m_ReadAt = std::chrono::steady_clock::now();
	if ("ini" == db.backend)
	{
		m_Rows.clear();
		m_DbRules.clear();
		m_Bad.clear();
		m_LeftOut.clear();
	}
	if (!enabled)
	{
		if (m_Enabled)
			std::cout << "Access: off" << std::endl;
		m_Enabled = false;
		return;
	}
	m_Refresh = g_Configure.GetUnsigned(k.refresh);
	m_LoginDays = g_Configure.GetUnsigned(k.logindays);
	m_Logins.SetNets(g_Configure.GetString(k.loginnet));
	if (!m_LoginsLoaded)
	{
		// once: after that urfd's own state is the newer one
		m_LoginsLoaded = true;
		const std::string &ini = g_Configure.GetPath();
		const auto slash = ini.rfind('/');
		const auto error = m_Logins.Load((std::string::npos == slash ? std::string() : ini.substr(0, slash + 1)) + "logins.dat", std::time(nullptr));
		if (!error.empty())
			std::cerr << "Access: " << error << std::endl;
	}
	m_Default = g_Configure.GetString(k.fallback);
	m_IniRules.clear();
	std::istringstream lines(g_Configure.GetString(k.rules));
	std::string line, err;
	while (std::getline(lines, line))
	{
		SAccessRule rule;
		if (!ParseAccessRule(line, rule, err))	// ReadData has checked them
			continue;
		NameModes(rule);
		m_IniRules.push_back(rule);
	}
	if ("ini" == db.backend)
		m_Read = std::time(nullptr);
	std::cout << "Access: " << m_IniRules.size() << " rules from urfd.ini, " << (m_Api ? "service " + m_Service + " decides the rest" : "Default = " + m_Default) << std::endl;
	Publish();
}

void CAccess::Publish(void)
{
	auto set = std::make_shared<SRules>();
	set->listen = m_Api ? EAccess::ask : ("deny" == m_Default) ? EAccess::no : EAccess::yes;
	set->talk = m_Api ? EAccess::ask : ("allow" == m_Default) ? EAccess::yes : EAccess::no;
	bool login = false;
	for (const auto *rules : { &m_IniRules, &m_DbRules })
		for (const auto &rule : *rules)
		{
			login = login || EAccess::login == rule.listen || EAccess::login == rule.talk;
			set->rules.Add(rule);
			for (const auto t : { rule.from, rule.until })
				if (t)
					set->changes.push_back(t);
		}
	std::sort(set->changes.begin(), set->changes.end());
	std::atomic_store(&m_Rules, std::shared_ptr<const SRules>(set));
	m_NeedsLogin = login;
	m_Enabled = true;
}

CAccess::SStatus CAccess::GetStatus(void) const
{
	const auto set = Rules();
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (!m_Enabled || !set)
		return { false, "ini", false, 0, 0, "", "", false, {} };
	std::lock_guard<std::mutex> ask(m_AskMutex);
	const bool program = !m_Service.empty() && m_Login;
	return { true, m_Api ? "api" : m_Db.backend, m_Api ? program : "ini" == m_Db.backend || m_Connected, set->rules.Size(), m_Read,
		m_Api ? "ask" : m_Default, m_Service, program, m_LeftOut };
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
	m_LeftOut.clear();
	m_Rows = std::move(rows);
	m_DbRules.clear();
	const size_t count = std::min(m_Rows.size(), kMaxAccessRows);
	if (m_Rows.size() > count)
	{
		const std::string many = "more than " + std::to_string(kMaxAccessRows) + " rows, only the first " + std::to_string(kMaxAccessRows) + " count";
		bad.insert(many);
		m_LeftOut[many] = 0;
	}
	for (size_t i = 0; i < count; i++)
	{
		SAccessRule rule;
		std::string err;
		if (ParseAccessRow(m_Rows[i], rule, err))
		{
			const std::string unknown = NameModes(rule);
			if (m_Service.empty() && (EAccess::ask == rule.listen || EAccess::ask == rule.talk))
				err = "ask needs Service";
			else if (!unknown.empty())
				err = "unknown protocol \"" + unknown + "\"";
		}
		if (err.empty())
			m_DbRules.push_back(rule);
		else
		{
			bad.insert("row " + m_Rows[i].id + " left out: " + err);
			m_LeftOut[AccessReason(err)]++;
		}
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

EAccess CAccess::Find(const CCallsign &callsign, EProtocol protocol, char module, bool talk, const CIp &ip, SAccessWho &who) const
{
	const auto set = Rules();
	if (!m_Enabled || !set)
		return EAccess::yes;
	who = { SendsDmrid(protocol, talk) ? callsign.GetDmrid() : 0, callsign.GetBase() };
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
	}, ip.GetAddress());
	g_LDid.Unlock();
	if (rule)
		return talk ? rule->talk : rule->listen;
	return talk ? set->talk : set->listen;
}

CAccess::EAnswer CAccess::Decide(const CCallsign &callsign, EProtocol protocol, char module, bool talk, const CIp &ip, const CClient *client, bool report)
{
	SAccessWho who;
	switch (Find(callsign, protocol, module, talk, ip, who))
	{
	case EAccess::yes: return EAnswer::yes;
	case EAccess::no:  return EAnswer::no;
	case EAccess::login:
		// a node of the SVXServer is asked for once it has logged in
		if (EProtocol::svx == protocol || (client && IsProven(*client)) || (!client && !talk))
			return EAnswer::yes;
		if (client && report && RejectLog(("Access: no login on module " + std::string(1, module)).c_str(), client->GetIp().GetAddress()))
			std::cout << "Access: " << client->GetCallsign() << " @ " << client->GetIp() << " has not logged in with a password, module " << module << " needs that to " << (talk ? "talk" : "listen") << std::endl;
		return talk ? EAnswer::no : EAnswer::login;
	case EAccess::ask: break;
	}
	return Ask(who, protocol, module, talk, client);
}

CAccess::EAnswer CAccess::MayListen(const CCallsign &callsign, EProtocol protocol, char module, const CIp &ip, bool report, const CClient *client)
{
	if (!m_Enabled)
		return EAnswer::yes;
	const auto answer = Decide(callsign, protocol, module, false, ip, client, report);
	if (report && EAnswer::no == answer && RejectLog(("Access: links to module " + std::string(1, module)).c_str(), ip.GetAddress()))
		std::cout << "Access: " << callsign << " @ " << ip << " may not listen on module " << module << " using protocol " << g_GateKeeper.ProtocolName(protocol) << std::endl;
	return answer;
}

CAccess::EAnswer CAccess::MayTalk(const CCallsign &callsign, EProtocol protocol, char module, const CIp &ip, const CClient *client)
{
	return m_Enabled ? Decide(callsign, protocol, module, true, ip, client) : EAnswer::yes;
}

bool CAccess::HasLinkRules(void) const
{
	const auto set = Rules();
	return m_Enabled && set && set->rules.HasLinks();
}

bool CAccess::MayLink(EProtocol protocol, char module, bool talk) const
{
	const auto set = Rules();
	if (!m_Enabled || !set || !set->rules.HasLinks())
		return true;
	const auto *rule = set->rules.FindLink(ModeOf(protocol), module, std::time(nullptr));
	return !rule || EAccess::yes == (talk ? rule->talk : rule->listen);
}

CAccess::EAnswer CAccess::MayTalk(const CCallsign &callsign, const CClient &client, char module)
{
	if (!m_Enabled || EProtocol::service == client.GetProtocol())
		return EAnswer::yes;
	if (client.IsPeer() || client.IsLink())
		return MayLink(client.GetProtocol(), module, true) ? EAnswer::yes : EAnswer::no;
	if (module != '-')
	{
		const auto listen = MayListen(client.GetCallsign(), client.GetProtocol(), module, client.GetIp(), false, &client);
		if (EAnswer::yes != listen)
			return EAnswer::login == listen ? EAnswer::no : listen;
	}
	return MayTalk(callsign, client.GetProtocol(), module, client.GetIp(), &client);
}

////////////////////////////////////////////////////////////////////////////////////////
// the program

CAccess::EAnswer CAccess::Ask(const SAccessWho &who, EProtocol protocol, char module, bool talk, const CClient *client)
{
	// a node of the SVXServer is asked for once it has logged in with its callsign
	const char *auth = EProtocol::svx == protocol ? "login" : client ? client->GetAuth(who.dmrid) : "none";
	const SAccessKey key { who.dmrid && !who.guessed ? std::to_string(who.dmrid) : who.callsign, ModeOf(protocol), module, talk, auth };
	if (key.who.empty())
		return EAnswer::no;
	uint64_t ref = 0;
	uint32_t login;
	{
		std::lock_guard<std::mutex> lock(m_AskMutex);
		switch (m_Answers.Get(key, who, CAccessAnswers::Clock::now(), ref))
		{
		case CAccessAnswers::EResult::yes:   return EAnswer::yes;
		case CAccessAnswers::EResult::no:    return EAnswer::no;
		case CAccessAnswers::EResult::open:  return EAnswer::pending;
		case CAccessAnswers::EResult::waits: return EAnswer::waiting;
		case CAccessAnswers::EResult::ask:   break;
		}
		login = m_Login;
	}
	const nlohmann::json from = { { "id", who.dmrid }, { "call", who.callsign }, { "mode", key.mode }, { "via", CServiceProtocol::Via(protocol) }, { "auth", auth } };
	g_Services.Send(login, { { "type", "access" }, { "ref", ref }, { "ask", talk ? "talk" : "listen" }, { "from", from }, { "module", std::string(1, module) } });
	return EAnswer::pending;
}

void CAccess::Changed(void)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Changed = true;
}

void CAccess::OnService(uint32_t login)
{
	{
		std::lock_guard<std::mutex> lock(m_AskMutex);
		m_Login = login;
		m_Answers.Connected(0 != login);
	}
	Changed();	// who is linked without an answer that counts
}

void CAccess::OnResult(const SService &service, uint32_t login, const nlohmann::json &message)
{
	const auto ref = message.value("ref", nlohmann::json());
	const std::string decision = message.value("decision", "");
	const int64_t ttl = message.value("ttl", int64_t(std::chrono::seconds(CAccessAnswers::kMaxTtl).count()));
	std::string wrong;
	if (!service.access)
		wrong = "not allowed (Allow = access)";
	else if (decision != "allow" && decision != "deny" && decision != "wait")
		wrong = "decision: allow, deny or wait";
	else
	{
		std::lock_guard<std::mutex> lock(m_AskMutex);
		if (!m_Answers.Answer(ref.get<uint64_t>(), "allow" == decision ? CAccessAnswers::EDecision::allow : "deny" == decision ? CAccessAnswers::EDecision::deny : CAccessAnswers::EDecision::wait,
			std::chrono::seconds(ttl), CAccessAnswers::Clock::now()))
			wrong = "ref: no open question";
	}
	if (!wrong.empty())
		g_Services.Send(login, ServiceError(ref, wrong));
	else
		Changed();
}

void CAccess::OnRevoke(const SService &service, uint32_t login, const nlohmann::json &message)
{
	const auto who = message.value("who", nlohmann::json(""));
	const std::string module = message.value("module", "*");
	SAccessRule rule;
	std::string wrong;
	if (!service.access)
		wrong = "not allowed (Allow = access)";
	else
		ParseAccessRow({ who.is_number_unsigned() ? std::to_string(who.get<uint64_t>()) : who.get<std::string>(), "", module, "", "", "", "", "" }, rule, wrong);
	if (!wrong.empty())
	{
		g_Services.Send(login, ServiceError(message.value("ref", nlohmann::json()), wrong));
		return;
	}
	CAccessRules rules;
	rules.Add(rule);
	bool any;
	{
		std::lock_guard<std::mutex> lock(m_AskMutex);
		any = m_Answers.Revoke([&rules](const SAccessWho &station, char m)
		{
			return nullptr != rules.Find(station, "", m, 0, [&station](uint32_t id)
			{
				// one of the IDs of its callsign
				g_LDid.Lock();
				const auto *found = g_LDid.FindCallsign(id);
				const bool same = found && CCallsign(*found).GetBase() == station.callsign;
				g_LDid.Unlock();
				return same;
			});
		});
	}
	if (any)
		Changed();
}

////////////////////////////////////////////////////////////////////////////////////////
// the logins

// a password of its own: what the client itself says
static bool HasLogin(const CClient &client)
{
	return EProtocol::svx == client.GetProtocol() || 0 == strcmp("login", client.GetAuth(client.GetCallsign().GetDmrid()));
}

bool CAccess::IsProven(const CClient &client) const
{
	return HasLogin(client) || m_Logins.Has(client.GetCallsign().GetBase(), client.GetIp().GetAddress(), std::time(nullptr));
}

bool CAccess::SeeLogins(void)
{
	bool any = false;
	const auto now = std::time(nullptr);
	CClients *clients = g_Reflector.GetClients();
	for (const auto &client : *clients)
		if (!client->IsPeer() && !client->IsLink() && HasLogin(*client))
			any = m_Logins.Seen(client->GetCallsign().GetBase(), client->GetIp().GetAddress(), now) || any;
	g_Reflector.ReleaseClients();
	return any;
}

void CAccess::SaveLogins(void)
{
	const auto error = m_Logins.Save();
	if (!error.empty() && RejectLog("Access: logins.dat", ""))
		std::cerr << "Access: " << error << std::endl;
}

nlohmann::json CAccess::LinksOf(const std::string &callsign, const std::string &address) const
{
	const auto now = std::time(nullptr);
	const auto place = m_Logins.Place(address);
	auto links = nlohmann::json::array();
	CClients *clients = g_Reflector.GetClients();
	for (const auto &client : *clients)
	{
		if (client->IsPeer() || client->IsLink() || EProtocol::service == client->GetProtocol() || client->GetCallsign().GetBase() != callsign)
			continue;
		auto link = NodeJson(*client);	// the address as the dashboard shows it
		const std::string ip = client->GetIp().GetAddress();
		link["here"] = !place.empty() && place == m_Logins.Place(ip);
		link["until"] = m_Logins.AllowedUntil(callsign, ip, now);	// 0: not by the page
		link["proven"] = IsProven(*client);
		link["login"] = HasLogin(*client);	// its own; proven without it: that of another link
		if (client->IsMuted())
		{
			link["reflector_module"] = link["modules"] = std::string(1, client->GetSetModule());	// the one it waits for
			link.erase("login_needed");
		}
		const auto *dmr = dynamic_cast<const CDmrmmdvmClient *>(client.get());
		if (dmr && !link["proven"])
			link["modules"] = link["modules"].get<std::string>() + dmr->GetRefusedModules();
		link["possible"] = !m_Logins.Place(ip).empty();
		links.push_back(link);
	}
	g_Reflector.ReleaseClients();
	return links;
}

nlohmann::json CAccess::LoginPage(const nlohmann::json &request, const std::string &address)
{
	const auto error = [](const std::string &message, const std::string &code = "") -> nlohmann::json
	{
		nlohmann::json j = { { "status", "error" }, { "message", message } };
		if (!code.empty())
			j["code"] = code;
		return j;
	};
	if (!HasLoginPage())
		return error("no rule of [Access] asks for a login");
	const std::string cmd = request["cmd"];
	const auto text = [&request](const char *key) { return request.contains(key) && request[key].is_string() ? request[key].get<std::string>() : std::string(); };
	const auto now = std::time(nullptr);

	if ("link_login" == cmd)
	{
		const std::string who = CLinkLogins::Home(address);
		const std::string user = text("user"), password = text("password");
		if (m_LoginPause.IsPaused(who))
			return error("too many attempts, try again later");
		if (user.empty() || user.size() > 9 || user.find_first_not_of("0123456789") != std::string::npos || password.empty())
			return error("a DMR ID and its password");
		// a hotspot's ID may have a suffix of two digits, as at its login
		const auto raw = uint32_t(std::stoul(user));
		const uint32_t id = raw > 9999999 ? raw / 100 : raw;
		auto &protocols = g_Reflector.GetProtocols();
		protocols.Lock();
		auto *mmdvm = static_cast<CDmrmmdvmProtocol *>(protocols.FindByType(EProtocol::dmrmmdvm));
		protocols.Unlock();
		if (!mmdvm)
			return error("the MMDVM server is off");
		switch (mmdvm->CheckPassword(id, password))
		{
		case CCredentialStore::EResult::error:
			return error("the logins cannot be read right now, try again in a moment", "retry");
		case CCredentialStore::EResult::notfound:
			m_LoginPause.Failed(who);
			std::cerr << "Access: login on the dashboard failed from " << address << std::endl;
			return error("wrong DMR ID or password");
		case CCredentialStore::EResult::found:
			break;
		}
		m_LoginPause.Passed(who);
		const std::string callsign = CCallsign("", id).GetBase();
		if (callsign.empty())
			return error("this ID is not in the DMR ID database");
		std::random_device rd;
		std::ostringstream ticket;
		for (int i = 0; i < 4; i++)
			ticket << std::hex << std::setfill('0') << std::setw(8) << rd();
		{
			std::lock_guard<std::mutex> lock(m_TicketMutex);
			for (auto it = m_Tickets.begin(); it != m_Tickets.end(); )
				it = now < it->second.until ? std::next(it) : m_Tickets.erase(it);
			m_Tickets[ticket.str()] = { callsign, now + kTicketTime };
		}
		return { { "status", "ok" }, { "ticket", ticket.str() }, { "callsign", callsign }, { "days", unsigned(m_LoginDays) }, { "links", LinksOf(callsign, address) } };
	}

	std::string callsign;
	{
		std::lock_guard<std::mutex> lock(m_TicketMutex);
		const auto it = m_Tickets.find(text("ticket"));
		if (it == m_Tickets.end() || now >= it->second.until)
			return error("sign in again", "auth");
		callsign = it->second.callsign;
		if ("link_logout" == cmd)
		{
			m_Tickets.erase(it);
			return { { "status", "ok" } };
		}
		it->second.until = now + kTicketTime;
	}
	if ("link_allow" == cmd || "link_end" == cmd)
	{
		const uint32_t id = request.contains("link") && request["link"].is_number_unsigned() ? request["link"].get<uint32_t>() : 0;
		std::string ip;
		CClients *clients = g_Reflector.GetClients();
		for (const auto &client : *clients)
			if (client->GetId() == id && !client->IsPeer() && !client->IsLink() && client->GetCallsign().GetBase() == callsign)
				ip = client->GetIp().GetAddress();
		g_Reflector.ReleaseClients();
		if (ip.empty())
			return error("this link is gone, reload the page to see those there are now");
		if ("link_end" == cmd)
			m_Logins.Take(callsign, ip);
		else if (!m_Logins.Allow(callsign, ip, now + std::time_t(m_LoginDays) * 86400))
			return error("this link cannot be allowed");
		std::cout << "Access: " << callsign << " @ " << ip << ("link_end" == cmd ? " is no longer allowed" : " is allowed") << " by the dashboard's login page" << std::endl;
		Changed();
	}
	return { { "status", "ok" }, { "callsign", callsign }, { "days", unsigned(m_LoginDays) }, { "links", LinksOf(callsign, address) } };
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
		bool answers;	// one is over, or did not come in time
		{
			std::lock_guard<std::mutex> ask(m_AskMutex);
			answers = m_Answers.Tick(std::chrono::steady_clock::now()) && m_Enabled;
		}
		bool logins = false;	// a new one, or one is over
		if (m_Enabled && m_NeedsLogin)
		{
			lock.unlock();
			logins = SeeLogins();
			logins = m_Logins.Tick(now) || logins;
			SaveLogins();
			lock.lock();
			if (m_Stop)
				return;
		}
		if (!m_Changed && !passed && !loaded && !answers && !logins)
			continue;
		m_Changed = false;
		lock.unlock();
		if (m_NeedsLogin)
			SeeLogins();	// perhaps only since this reload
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
		if (owner && stream->IsOpen() && IsOver(MayTalk(stream->GetUserCallsign(), *owner, module)))
			stream->Cut();
		g_Reflector.ReleaseClients();
	}
	g_Private.CheckAccess();
}
