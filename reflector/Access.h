#pragma once

// Access -- who may listen and talk ([Access] in urfd.ini, AccessRules.h)
//
// Every link of a client asks MayListen, every transmission MayTalk; without [Access] both
// say yes and nothing runs. The rules only restrict: the gatekeeper's lists, Protocols<M> and
// the passwords count before them. A change (a reload, a rule's from or until, a newly loaded
// DMR ID database) is applied to the clients that are linked and to those that talk by a thread of its own, within a second.
// Links to other reflectors and networks (CClient::IsPeer, IsLink) are not asked. A refusal has
// a log line, a yes has none.
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <atomic>
#include <condition_variable>
#include <ctime>
#include <future>
#include <memory>
#include <mutex>
#include <string>

#include "AccessRules.h"
#include "Callsign.h"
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
		bool connected;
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
		std::time_t read = 0;
	};

	void Load(void);
	std::shared_ptr<const SRules> Rules(void) const { return std::atomic_load(&m_Rules); }
	EAccess Find(const CCallsign &, EProtocol, char module, bool talk) const;
	void Thread(void);
	// the clients and transmissions of now against the rules of now
	void Recheck(void);

	std::atomic<bool> m_Enabled { false };
	std::shared_ptr<const SRules> m_Rules;	// atomic_load, atomic_store

	std::future<void> m_Future;	// runs since [Access] was there first
	std::mutex m_Mutex;
	std::condition_variable m_Wake;
	bool m_Stop = false;		// under m_Mutex
	bool m_Changed = false;		// under m_Mutex: other rules
};
