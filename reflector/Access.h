#pragma once

// Access -- who may listen and talk ([Access] in urfd.ini, AccessRules.h)
//
// Every link of a client asks MayListen, every transmission MayTalk; without [Access] both
// say yes and nothing runs. The rules only restrict: the gatekeeper's lists, Protocols<M> and
// the passwords count before them. A change (a reload, a rule's from or until, a newly loaded
// DMR ID database) is applied to the clients that are linked and to those that talk by a thread of its own, within a second.
// With a database (Backend) that thread also reads its table, every Refresh seconds on a new
// connection: at most kMaxAccessRows rows, added after the rules of urfd.ini. Until it was read
// the first time those and Default count, and when it cannot be read any more its last rules
// stay. While a query waits (at most Timeout for each of connecting, creating the table and
// reading) a change is applied to the ones already linked only after it.
// Where a rule says ask, and with Backend = api for everybody no rule of urfd.ini is about, a
// program decides, the one of the operator's own (ServiceHub.h) with the right to access:
//   {"type":"access","ref":1,"ask":"listen","from":{"id":1234567,"call":"N0CALL","mode":"M17","via":"m17","auth":"none"},"module":"S"}
//   {"type":"access_result","ref":1,"decision":"allow","ttl":86400}
//   {"type":"revoke","who":"N0CALL","module":"S"}
// ask: listen or talk; mode: the protocol as in a rule; module "-": private calls and messages.
// decision: allow, deny or wait (it comes later, within 10 minutes; meanwhile who is linked or
// talks may no longer). An answer counts for that auth only. ttl: seconds the answer
// counts, 10 to 86400. revoke ends the answers about who (as in a rule), without module on all of
// them, and what is linked is asked again. Nobody waits for the program: until it has answered
// the answer is pending, after AskTimeout and without the program it is OnTimeout's. The answers
// are kept in memory only (AccessAnswers.h) and nothing shows them.
// Where a rule says listen=login or talk=login the link has to be proven (LinkLogins.h): the client logged in with a
// password itself, or its callsign did so from the same address, with a hotspot that is linked now
// or on the dashboard's login page (for LoginDays; LoginPage()), which is there when a rule asks for a login.
// Links to other reflectors and networks (CClient::IsPeer, IsLink) and services are not asked.
// A refusal has a log line, a yes has none.
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "AccessAnswers.h"
#include "AccessRules.h"
#include "Callsign.h"
#include "CredentialStore.h"
#include "Defines.h"
#include "IP.h"
#include "LinkLogins.h"
#include "LoginPause.h"
#include "ServiceMessage.h"

class CClient;

class CAccess
{
public:
	bool Start(void);	// true on an error
	void Stop(void);
	void Reload(void);
	bool IsEnabled(void) const { return m_Enabled; }

	// Not decided yet: nothing is opened, and nothing is refused where the client tries again by
	// itself. pending: just asked, who is linked or talks goes on. waiting: the program said
	// "wait", who is linked or talks may no longer. login: a no to a client that listens and is
	// not proven, which stays connected for that; without a client the answer is yes, it is
	// asked again once there is one
	enum class EAnswer { yes, no, pending, waiting, login };
	static bool IsUndecided(EAnswer a) { return EAnswer::pending == a || EAnswer::waiting == a; }
	static bool IsOver(EAnswer a) { return EAnswer::no == a || EAnswer::waiting == a || EAnswer::login == a; }	// for who is linked or talks
	// From any thread, also with the clients locked; neither waits. report: a no is logged, the
	// first of an address on a module each hour. client: the one that asks, when there is one yet
	EAnswer MayListen(const CCallsign &, EProtocol, char module, const CIp &, bool report = true, const CClient *client = nullptr);
	EAnswer MayTalk(const CCallsign &, EProtocol, char module, const CIp &, const CClient *client = nullptr);	// module '-': private calls and messages
	// the same for a client's transmission: also whether the client may be linked there, and yes
	// for the ones that are not asked
	EAnswer MayTalk(const CCallsign &, const CClient &, char module);

	// a link to another reflector or network: whether it gets what is on the module (talk: may bring
	// something in). Only a rule for link says no; '-': private calls and messages
	bool MayLink(EProtocol, char module, bool talk) const;
	bool HasLinkRules(void) const;

	// the program with the right to access has logged in, 0: it is gone. On the hub's thread
	void OnService(uint32_t login);

	// the dashboard's login page, for everybody: "link_login" (user: a DMR ID, password: its own of
	// the MMDVM server) answers with a ticket and the links of its callsign, "link_allow" and
	// "link_end" (ticket, link: a client's id) change one, "link_list" (ticket) shows them again and
	// "link_logout" ends the ticket, which else holds for an hour after its last use. address: the browser's. It may wait for
	// the database of the logins
	bool HasLoginPage(void) const { return m_Enabled && m_NeedsLogin; }
	nlohmann::json LoginPage(const nlohmann::json &request, const std::string &address);

	struct SStatus
	{
		bool enabled;
		std::string backend;
		bool connected;		// the last reading of the database worked, with api: the program is there; always with ini
		size_t rules;
		std::time_t read;	// when they were read last, 0: never
		std::string fallback;	// where no rule counts: Default, with api "ask"
		std::string service;	// the program that is asked, empty: none
		bool program;		// it is connected
		std::map<std::string, size_t> leftOut;	// what is wrong with rows of the table: how many, 0: not counted
	};
	SStatus GetStatus(void) const;

private:
	// the rules of one reading, never changed after
	struct SRules
	{
		CAccessRules rules;
		EAccess listen = EAccess::yes, talk = EAccess::yes;	// where no rule counts
		std::vector<std::time_t> changes;	// every from and until, sorted
	};

	void Load(void);
	// with m_Mutex held: m_Rules from the rules of urfd.ini and the ones of the database
	void Publish(void);
	// reads the table; lock (of m_Mutex) is open while the database is asked
	void ReadDatabase(std::unique_lock<std::mutex> &lock);
	void TakeRows(std::vector<SAccessRow> &&rows);
	std::shared_ptr<const SRules> Rules(void) const { return std::atomic_load(&m_Rules); }
	// who: the station as the rules know it
	EAccess Find(const CCallsign &, EProtocol, char module, bool talk, const CIp &, SAccessWho &who) const;
	EAnswer Decide(const CCallsign &, EProtocol, char module, bool talk, const CIp &, const CClient *client, bool report = true);
	// what the program says, and asks it
	EAnswer Ask(const SAccessWho &who, EProtocol, char module, bool talk, const CClient *client);
	void OnResult(const SService &, uint32_t login, const nlohmann::json &);
	void OnRevoke(const SService &, uint32_t login, const nlohmann::json &);
	void Changed(void);
	// whether the client's callsign is proven, with the clients locked or not
	bool IsProven(const CClient &) const;
	bool SeeLogins(void);	// those of the clients linked now, true: there is a new one
	void SaveLogins(void);
	nlohmann::json LinksOf(const std::string &callsign, const std::string &address) const;
	void Thread(void);
	// the clients and transmissions of now against the rules of now
	void Recheck(void);

	std::atomic<bool> m_Enabled { false };
	std::shared_ptr<const SRules> m_Rules;	// atomic_load, atomic_store

	std::future<void> m_Future;	// runs since [Access] was there first
	mutable std::mutex m_Mutex;	// never held while the database is asked
	std::condition_variable m_Wake;
	// all of these under m_Mutex
	bool m_Stop = false;
	bool m_Changed = false;		// other rules
	unsigned m_Loads = 0;		// how often urfd.ini was read: a reading begun before counts no more
	std::string m_Default;
	bool m_Api = false;			// Backend = api
	std::string m_Service;		// its id, empty: nobody is asked
	std::vector<SAccessRule> m_IniRules, m_DbRules;
	SCredConfig m_Db;			// backend "ini": none
	unsigned m_Refresh = 60;	// seconds
	std::chrono::steady_clock::time_point m_ReadAt;	// the next reading
	bool m_Known = false;		// this database has been read: nothing is created in it any more
	bool m_Connected = false, m_Failed = false;	// m_Failed: the error is in the log
	std::time_t m_Read = 0;
	std::vector<SAccessRow> m_Rows;	// of the last reading
	std::set<std::string> m_Bad;	// what is wrong with them, as logged
	std::map<std::string, size_t> m_LeftOut;	// the same for SStatus

	CLinkLogins m_Logins;
	std::atomic<bool> m_NeedsLogin { false };	// a rule says so
	std::atomic<unsigned> m_LoginDays { 30 };
	bool m_LoginsLoaded = false;	// under m_Mutex
	CLoginPause m_LoginPause;		// by the browser's place
	static constexpr std::time_t kTicketTime = 3600;
	struct STicket { std::string callsign; std::time_t until; };
	std::mutex m_TicketMutex;
	std::map<std::string, STicket> m_Tickets;	// of the page's logins

	mutable std::mutex m_AskMutex;	// held alone, or taken with m_Mutex held
	// under m_AskMutex
	CAccessAnswers m_Answers;
	uint32_t m_Login = 0;		// of the program, 0: not connected
};
