#pragma once

// LoginPause -- no logins for a while after a wrong password, longer with every further one,
// so that passwords cannot be guessed at any speed; and the comparison of a secret
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <algorithm>
#include <chrono>
#include <mutex>
#include <string>
#include <unordered_map>

// in constant time
inline bool SameSecret(const std::string &given, const std::string &secret)
{
	size_t diff = given.size() ^ secret.size();	// no early return: the time tells no length
	for (size_t i = 0; i < given.size(); i++)
		diff |= (unsigned char)given[i] ^ (unsigned char)(i < secret.size() ? secret[i] : 0);
	return 0 == diff;
}

class CLoginPause
{
	using Clock = std::chrono::steady_clock;

public:
	// who: the address, any thread
	bool IsPaused(const std::string &who, Clock::time_point now = Clock::now()) const
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		const auto it = m_Failures.find(who);
		if (it == m_Failures.end())
			return false;
		const unsigned shift = std::min(it->second.count - 1, 16u);
		return now - it->second.last < std::chrono::seconds(std::min<long>(long(kFirst) << shift, kMax));
	}

	void Failed(const std::string &who, Clock::time_point now = Clock::now())
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		// forget old failures, and the oldest ones when too many addresses tried
		for (auto it = m_Failures.begin(); it != m_Failures.end(); )
		{
			if (now - it->second.last > std::chrono::seconds(kKeep))
				it = m_Failures.erase(it);
			else
				++it;
		}
		while (m_Failures.size() >= kEntries)
			m_Failures.erase(std::min_element(m_Failures.begin(), m_Failures.end(),
				[](const auto &a, const auto &b) { return a.second.last < b.second.last; }));
		auto &f = m_Failures[who];
		f.count++;
		f.last = now;
	}

	void Passed(const std::string &who)
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Failures.erase(who);
	}

	void Clear(void)
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Failures.clear();
	}

private:
	static constexpr int kFirst = 2;		// seconds without logins after the first one, then doubling
	static constexpr int kMax = 300;		// up to this
	static constexpr int kKeep = 3600;		// seconds a failure is remembered
	static constexpr size_t kEntries = 4096;	// remembered at most

	struct SFailures { unsigned count = 0; Clock::time_point last; };
	mutable std::mutex m_Mutex;
	std::unordered_map<std::string, SFailures> m_Failures;
};
