#pragma once

// PrivateIds of an [MMDVMClient] or [OpenBridge] section: the DMR IDs that private calls and
// messages reach through that connection. A whole ID, or a pattern: '?' is one digit, '*' at
// the end any number of them (262???, 262*)
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

class CPrivateIds
{
public:
	static constexpr int kWhole = 100;	// Match() of a whole ID, more than any pattern's

	// the entries of a list, separated by commas; the ones that are no ID or pattern go to bad
	static std::vector<std::string> Parse(const std::string &list, std::vector<std::string> &bad)
	{
		std::vector<std::string> ids;
		std::istringstream in(list);
		for (std::string id; std::getline(in, id, ','); )
		{
			id.erase(std::remove_if(id.begin(), id.end(), [](unsigned char c) { return std::isspace(c); }), id.end());
			if (!id.empty())
				(IsValid(id) ? ids : bad).push_back(id);
		}
		return ids;
	}

	void Set(const std::string &list)
	{
		std::vector<std::string> bad;	// inicheck and the start have named them
		auto ids = Parse(list, bad);
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Ids.swap(ids);
	}

	// 0: not one of them; kWhole: listed itself; else 1 and the digits the best pattern gives
	int Match(uint32_t dmrid) const
	{
		const std::string id = std::to_string(dmrid);
		int best = 0;
		std::lock_guard<std::mutex> lock(m_Mutex);
		for (const auto &p : m_Ids)
			best = std::max(best, Match(p, id));
		return best;
	}

private:
	static bool IsValid(const std::string &id)
	{
		const std::string digits = id.substr(0, id.size() - (id.back() == '*'));
		if (digits.size() > 8 || digits.find_first_not_of("0123456789?") != std::string::npos || id[0] == '0')
			return false;
		return digits.size() != id.size() || digits.find('?') != std::string::npos || std::stoul(digits) <= 0xFFFFFF;
	}

	static int Match(const std::string &pattern, const std::string &id)
	{
		if (pattern == id)
			return kWhole;
		const bool open = pattern.back() == '*';
		const size_t n = pattern.size() - open;
		if (open ? id.size() < n : id.size() != n)
			return 0;
		int digits = 1;
		for (size_t i = 0; i < n; i++)
		{
			if (pattern[i] == '?')
				continue;
			if (pattern[i] != id[i])
				return 0;
			digits++;
		}
		return digits;
	}

	mutable std::mutex m_Mutex;	// a reload sets them from its own thread
	std::vector<std::string> m_Ids;
};
