// LinkLogins -- which callsign has logged in with a password from which address
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <sstream>

#include <nlohmann/json.hpp>

#include "LinkLogins.h"
#include "ListFile.h"

// the address, an IPv6 one cut to bits6; empty: none that tells one from another
static std::string AddressText(AccessAddress a, int bits6)
{
	static const unsigned char mapped[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };
	static const unsigned char zero[8] = {};
	char text[INET6_ADDRSTRLEN];
	if (0 == memcmp(a.data(), mapped, sizeof(mapped)))
		return a[12] && inet_ntop(AF_INET, a.data() + 12, text, sizeof(text)) ? text : "";
	if (0 == memcmp(a.data(), zero, sizeof(zero)))
		return "";
	for (int i = 0; i < 16; i++)
		a[i] &= bits6 >= 8 * (i + 1) ? 0xff : bits6 <= 8 * i ? 0 : 0xff << (8 * (i + 1) - bits6);
	if (!inet_ntop(AF_INET6, a.data(), text, sizeof(text)))
		return "";
	return bits6 < 128 ? std::string(text) + "/" + std::to_string(bits6) : text;
}

std::string CLinkLogins::Place(const std::string &address) const
{
	AccessAddress a;
	bool v4;
	if (!ParseAccessAddress(address, a, v4))
		return "";
	int bits6;
	{
		std::lock_guard<std::mutex> lock(m_NetsMutex);
		for (const auto &[text, net] : m_Nets)
			if (net.Has(a))
				return text;
		bits6 = m_Bits6;
	}
	return AddressText(a, bits6);
}

std::string CLinkLogins::Home(const std::string &address)
{
	AccessAddress a;
	bool v4;
	const std::string text = ParseAccessAddress(address, a, v4) ? AddressText(a, 64) : "";
	return text.empty() ? address : text;
}

// two may have come into one network: the longer one
void CLinkLogins::Keep(std::map<Key, std::time_t> &allowed, const Key &key, std::time_t until)
{
	auto &end = allowed[key];
	end = std::max(end, until);
}

void CLinkLogins::SetNets(const std::string &list)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (list == m_NetList)
		return;
	m_NetList = list;
	{
		std::lock_guard<std::mutex> nets(m_NetsMutex);
		m_Nets.clear();
		m_Bits6 = 128;
		std::istringstream words(list);
		SAccessNet net;
		for (std::string word; words >> word; )
			if (ParseLoginNet(word, net, m_Bits6) && net.bits >= 0)
				m_Nets.emplace_back(word, net);
	}
	m_Seen.clear();		// soon seen again
	std::map<Key, std::time_t> allowed;
	for (const auto &[key, until] : m_Allowed)
		Keep(allowed, { key.first, Place(key.second.substr(0, key.second.find('/'))) }, until);
	m_Changed = m_Changed || allowed != m_Allowed;
	m_Allowed.swap(allowed);
}

bool CLinkLogins::Seen(const std::string &callsign, const std::string &address, std::time_t now)
{
	const auto place = Place(address);
	if (callsign.empty() || place.empty())
		return false;
	std::lock_guard<std::mutex> lock(m_Mutex);
	auto &last = m_Seen[{ callsign, place }];	// 0: new
	const bool fresh = now >= last + kGrace;
	last = now;
	return fresh;
}

bool CLinkLogins::Has(const std::string &callsign, const std::string &address, std::time_t now) const
{
	const Key key { callsign, Place(address) };
	if (key.first.empty() || key.second.empty())
		return false;
	std::lock_guard<std::mutex> lock(m_Mutex);
	const auto seen = m_Seen.find(key);
	if (seen != m_Seen.end() && now < seen->second + kGrace)
		return true;
	const auto allowed = m_Allowed.find(key);
	return allowed != m_Allowed.end() && now < allowed->second;
}

std::time_t CLinkLogins::AllowedUntil(const std::string &callsign, const std::string &address, std::time_t now) const
{
	const Key key { callsign, Place(address) };
	std::lock_guard<std::mutex> lock(m_Mutex);
	const auto it = m_Allowed.find(key);
	return it != m_Allowed.end() && now < it->second ? it->second : 0;
}

bool CLinkLogins::Allow(const std::string &callsign, const std::string &address, std::time_t until)
{
	const Key key { callsign, Place(address) };
	if (key.first.empty() || key.second.empty())
		return false;
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (m_Allowed.size() >= kEntries && !m_Allowed.count(key))
		return false;
	m_Allowed[key] = until;
	m_Changed = true;
	return true;
}

bool CLinkLogins::Take(const std::string &callsign, const std::string &address)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (!m_Allowed.erase({ callsign, Place(address) }))
		return false;
	return m_Changed = true;
}

bool CLinkLogins::Tick(std::time_t now)
{
	bool over = false;
	std::lock_guard<std::mutex> lock(m_Mutex);
	for (auto it = m_Seen.begin(); it != m_Seen.end(); )
	{
		if (now < it->second + kGrace)
			++it;
		else
		{
			it = m_Seen.erase(it);
			over = true;
		}
	}
	for (auto it = m_Allowed.begin(); it != m_Allowed.end(); )
	{
		if (now < it->second)
			++it;
		else
		{
			it = m_Allowed.erase(it);
			over = m_Changed = true;
		}
	}
	return over;
}

void CLinkLogins::Clear(void)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Seen.clear();
}

// {"N0CALL":{"192.0.2.7":1893456000}}
std::string CLinkLogins::Load(const std::string &path, std::time_t now)
{
	std::string content, error;
	std::map<Key, std::time_t> allowed;
	if (ReadWholeFile(path, content))
	{
		try
		{
			const auto j = nlohmann::json::parse(content);
			for (const auto &[callsign, places] : j.items())
				for (const auto &[place, until] : places.items())
					if (now < until.get<std::time_t>())
						// as the networks are now
						Keep(allowed, { callsign, Place(place.substr(0, place.find('/'))) }, until.get<std::time_t>());
		}
		catch (const std::exception &)
		{
			error = "it is damaged";
			allowed.clear();
		}
	}
	else if (ENOENT != errno)
		error = strerror(errno);
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Path = path;
	m_Allowed.swap(allowed);
	m_Changed = false;
	return error.empty() ? "" : "cannot read " + path + ": " + error + "; who logged in on the dashboard has to do it again";
}

std::string CLinkLogins::Save(void)
{
	std::lock_guard<std::mutex> file(m_FileMutex);
	nlohmann::json j = nlohmann::json::object();
	std::string path;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		if (!m_Changed || m_Path.empty())
			return "";
		m_Changed = false;
		path = m_Path;
		for (const auto &[key, until] : m_Allowed)
			j[key.first][key.second] = until;
	}
	const auto error = ReplaceFile(path, j.dump(1, '\t') + "\n", false);
	if (!error.empty())
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Changed = true;
	}
	return error;
}
