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
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "AccessRules.h"
#include "Callsign.h"
#include "CredentialStore.h"
#include "Defines.h"
#include "IP.h"

class CClient;

class CAccess
{
public:
	bool Start(void);	// true on an error
	void Stop(void);
	void Reload(void);
	bool IsEnabled(void) const { return m_Enabled; }

	// pending: not known yet. Then nothing is opened, and nothing is refused where the client
	// tries again by itself
	enum class EAnswer { yes, no, pending };
	// From any thread, also with the clients locked; neither waits. report: a no is logged, the
	// first of an address on a module each hour
	EAnswer MayListen(const CCallsign &, EProtocol, char module, const CIp &, bool report = true);
	EAnswer MayTalk(const CCallsign &, EProtocol, char module, const CIp &);	// module '-': private calls and messages
	// the same for a client's transmission: also whether the client may be linked there, and yes
	// for the ones that are not asked
	EAnswer MayTalk(const CCallsign &, const CClient &, char module);

	struct SStatus
	{
		bool enabled;
		std::string backend;
		bool connected;		// the last reading of the database worked; always with ini
		size_t rules;
		std::time_t read;	// when they were read last, 0: never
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
	EAccess Find(const CCallsign &, EProtocol, char module, bool talk) const;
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
	std::vector<SAccessRule> m_IniRules, m_DbRules;
	SCredConfig m_Db;			// backend "ini": none
	unsigned m_Refresh = 60;	// seconds
	std::chrono::steady_clock::time_point m_ReadAt;	// the next reading
	bool m_Known = false;		// this database has been read: nothing is created in it any more
	bool m_Connected = false, m_Failed = false;	// m_Failed: the error is in the log
	std::time_t m_Read = 0;
	std::vector<SAccessRow> m_Rows;	// of the last reading
	std::set<std::string> m_Bad;	// what is wrong with them, as logged
};
