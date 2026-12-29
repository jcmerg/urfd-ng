#pragma once

// AccessAnswers -- what a program decided about who may listen and talk (Access.h), and what it
// has been asked and not answered yet
//
// One question for a station, what stands behind its ID, a protocol and a module, and one for
// listening and one for talking; whoever needs the same answer meanwhile gets "open", or
// "waits" once the program has said that it takes longer. The questions and answers are
// only here, nothing lists them. Pure logic: no globals, no lock, the time is passed in.
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <tuple>

#include "AccessRules.h"

struct SAccessKey
{
	std::string who;	// the ID the station sends, else its callsign
	std::string mode;	// protocol name
	char module;		// '-': private calls and messages
	bool talk;
	std::string auth;	// of the question: somebody else may send with the same ID

	bool operator<(const SAccessKey &o) const { return std::tie(who, mode, module, talk, auth) < std::tie(o.who, o.mode, o.module, o.talk, o.auth); }
};

class CAccessAnswers
{
public:
	using Clock = std::chrono::steady_clock;
	using Time = Clock::time_point;

	static constexpr size_t kMax = 10000;		// stations' answers and questions
	static constexpr size_t kMaxAsked = 256;	// questions sent within the timeout: the program's queue holds twice as many
	static constexpr auto kOpen = std::chrono::seconds(60);		// an unanswered question may be answered so long, then it is asked again
	static constexpr auto kWait = std::chrono::minutes(10);		// the same after "wait"
	static constexpr auto kMinTtl = std::chrono::seconds(10);
	static constexpr auto kMaxTtl = std::chrono::hours(24);

	enum class EFallback { last, deny, allow };	// last: the last answer, also after its time, else deny
	// ask: a new question, to be sent with the ref; open: asked, within the timeout; waits:
	// the program said "wait"
	enum class EResult { yes, no, open, waits, ask };
	enum class EDecision { allow, deny, wait };

	void SetPolicy(std::chrono::milliseconds timeout, EFallback fallback)
	{
		m_Timeout = timeout;
		m_Fallback = fallback;
	}

	// the program is there or gone: what was asked before counts no more
	void Connected(bool connected)
	{
		m_Connected = connected;
		while (!m_Open.empty())
			Close(m_Open.begin()->first);
	}

	EResult Get(const SAccessKey &key, const SAccessWho &who, Time now, uint64_t &ref)
	{
		auto it = m_Entries.find(key);
		if (it != m_Entries.end() && it->second.answered && now < it->second.expires)
			return it->second.allow ? EResult::yes : EResult::no;
		if (!m_Connected)
			return Fallback(it);
		if (it != m_Entries.end() && it->second.ref)
		{
			if (now < it->second.until)
				return it->second.waits ? EResult::waits : now < it->second.asked + m_Timeout ? EResult::open : Fallback(it);
			Close(it->second.ref);
			it = m_Entries.find(key);
		}
		const auto asked = std::count_if(m_Open.begin(), m_Open.end(), [&](const auto &o) { return !o.second->second.waits && now < o.second->second.asked + m_Timeout; });
		if (size_t(asked) >= kMaxAsked)
		{
			m_Postponed = true;
			return EResult::open;
		}
		if (it == m_Entries.end())
		{
			MakeRoom(now);
			it = m_Entries.emplace(key, SEntry()).first;
			it->second.who = who;
		}
		auto &e = it->second;
		e.ref = ref = ++m_LastRef;
		e.asked = now;
		e.until = now + kOpen;
		e.waits = e.late = false;
		m_Open[ref] = it;
		return EResult::ask;
	}

	// false: there is no such question (any more)
	bool Answer(uint64_t ref, EDecision decision, std::chrono::seconds ttl, Time now)
	{
		const auto open = m_Open.find(ref);
		if (open == m_Open.end())
			return false;
		auto &e = open->second->second;
		if (EDecision::wait == decision)
		{
			e.waits = true;
			e.until = e.asked + kWait;
			return true;
		}
		e.answered = true;
		e.allow = EDecision::allow == decision;
		e.expires = now + std::clamp<std::chrono::seconds>(ttl, kMinTtl, kMaxTtl);
		e.expired = false;
		Close(ref);
		return true;
	}

	// ends the answers that are meant, also as the last ones; a question that is open stays.
	// true when there were any
	bool Revoke(const std::function<bool(const SAccessWho &, char module)> &meant)
	{
		bool any = false;
		for (auto it = m_Entries.begin(); it != m_Entries.end(); )
		{
			if (!it->second.answered || !meant(it->second.who, it->first.module))
			{
				it++;
				continue;
			}
			any = true;
			it->second.answered = false;
			it = it->second.ref ? std::next(it) : m_Entries.erase(it);
		}
		return any;
	}

	// true when Get may say something else than at the last call, by the time alone
	bool Tick(Time now)
	{
		bool changed = m_Postponed;
		m_Postponed = false;
		for (auto it = m_Entries.begin(); it != m_Entries.end(); )
		{
			auto &e = it->second;
			const auto next = std::next(it);
			if (e.answered && !e.expired && now >= e.expires)
				changed = e.expired = true;
			if (e.ref && !e.waits && !e.late && now >= e.asked + m_Timeout)
				changed = e.late = true;
			// an answer that is over is kept only for EFallback::last
			if (e.expired && EFallback::last != m_Fallback)
				e.answered = false;
			if (e.ref && now >= e.until)
			{
				changed = true;
				Close(e.ref);	// may take the entry away
			}
			else if (!e.ref && !e.answered)
				m_Entries.erase(it);
			it = next;
		}
		return changed;
	}

	void Clear(void)
	{
		m_Open.clear();
		m_Entries.clear();
	}

	size_t Size(void) const { return m_Entries.size(); }

private:
	struct SEntry
	{
		SAccessWho who;
		bool answered = false, allow = false, expired = false;
		Time expires;
		uint64_t ref = 0;	// of the open question, 0: none
		bool waits = false, late = false;
		Time asked, until;
	};
	using Entries = std::map<SAccessKey, SEntry>;

	EResult Fallback(Entries::const_iterator it) const
	{
		const bool allow = EFallback::last == m_Fallback ? it != m_Entries.end() && it->second.answered && it->second.allow : EFallback::allow == m_Fallback;
		return allow ? EResult::yes : EResult::no;
	}

	void Close(uint64_t ref)
	{
		const auto open = m_Open.find(ref);
		const auto it = open->second;
		m_Open.erase(open);
		it->second.ref = 0;
		if (!it->second.answered)
			m_Entries.erase(it);
	}

	// for one more: the expired ones go first, then the one that ends next
	void MakeRoom(Time now)
	{
		if (m_Entries.size() < kMax)
			return;
		const auto end = [](const SEntry &e) { return e.ref ? e.until : e.expires; };
		auto first = m_Entries.begin();
		for (auto it = m_Entries.begin(); it != m_Entries.end(); )
		{
			const auto next = std::next(it);
			if (!it->second.ref && now >= it->second.expires)
			{
				if (first == it)
					first = next;
				m_Entries.erase(it);
			}
			else if (end(it->second) < end(first->second))
				first = it;
			it = next;
		}
		if (m_Entries.size() < kMax)
			return;
		if (first->second.ref)
			m_Open.erase(first->second.ref);
		m_Entries.erase(first);
	}

	std::chrono::milliseconds m_Timeout { 1000 };
	EFallback m_Fallback = EFallback::last;
	bool m_Connected = false, m_Postponed = false;
	uint64_t m_LastRef = 0;
	Entries m_Entries;
	std::map<uint64_t, Entries::iterator> m_Open;	// by ref
};
