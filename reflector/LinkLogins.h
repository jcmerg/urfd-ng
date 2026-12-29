#pragma once

// LinkLogins -- which callsign has logged in with a password from which address
//
// DCS, DExtra, DPlus, G3, YSF, NXDN, P25 and M17 send a callsign only. Such a link is proven
// (listen=login or talk=login in a rule of [Access], Access.h) when the same callsign logged in from the same
// address: with a hotspot, node or radio that is linked now (Seen, kept for kGrace after it),
// or on the dashboard's login page (Allow, for LoginDays).
// Only what the page allowed is kept in a file, logins.dat beside urfd.ini: callsign, address
// and end, nothing else, and gone when it is over. All of it may be called from any thread;
// only Load and Save touch the file. The time is passed in.
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <ctime>
#include <map>
#include <mutex>
#include <string>
#include <utility>

class CLinkLogins
{
public:
	static constexpr std::time_t kGrace = 600;	// seconds a login counts after it is gone
	static constexpr size_t kEntries = 10000;	// allowed by the page at most

	// what stands for a connection: an IPv4 address, or the /64 network of an IPv6 one, whose
	// devices change the rest. Empty: no address that tells one from another
	static std::string Place(const std::string &address);

	// address: as text, in all of them
	bool Seen(const std::string &callsign, const std::string &address, std::time_t now);	// true: it did not count before
	bool Has(const std::string &callsign, const std::string &address, std::time_t now) const;
	// until when the page allowed it, 0: it did not
	std::time_t AllowedUntil(const std::string &callsign, const std::string &address, std::time_t now) const;
	bool Allow(const std::string &callsign, const std::string &address, std::time_t until);	// false: too many, or no address
	bool Take(const std::string &callsign, const std::string &address);	// back; false: there was none
	// forgets what is over, true when there was something
	bool Tick(std::time_t now);
	void Clear(void);	// all but the file

	// an error or an empty string, also when there is no file
	std::string Load(const std::string &path, std::time_t now);
	std::string Save(void);	// when something changed

private:
	using Key = std::pair<std::string, std::string>;	// callsign, place

	mutable std::mutex m_Mutex;
	std::map<Key, std::time_t> m_Seen;		// when last
	std::map<Key, std::time_t> m_Allowed;	// until when
	bool m_Changed = false;
	std::string m_Path;
	std::mutex m_FileMutex;
};
