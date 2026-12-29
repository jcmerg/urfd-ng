#pragma once

// AccessRules -- which rule counts for a station
//
// A rule says who (an ID, a callsign, a pattern or everyone), from which address, may listen and talk, on which
// protocol and modules, and when. Find() gives the most exact rule that applies. Pure logic:
// no globals, no lock (the set is filled first, then only read), the time is passed in.
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <array>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <functional>
#include <string>
#include <vector>

enum class EAccess { no, yes, ask, login };	// login: over a link that is proven (LinkLogins.h)

using AccessAddress = std::array<uint8_t, 16>;	// an IPv4 one as ::ffff:a.b.c.d
bool ParseAccessAddress(const std::string &text, AccessAddress &out, bool &v4);

// "192.0.2.7", "192.0.2.0/24", "2001:db8:1:2::/64"
struct SAccessNet
{
	AccessAddress net {};
	int bits = -1;		// how many of its bits count, -1 = any address

	bool Parse(const std::string &text);
	bool Has(const AccessAddress &address) const;
};

// a word of [Access] LoginNet: a network, "ipv6/64" (bits6: each IPv6 network of that size) or "none"
bool ParseLoginNet(const std::string &word, SAccessNet &net, int &bits6);

// who of a rule for the links to other reflectors and networks, which no other rule is for
inline constexpr const char *kAccessLink = "LINK";

struct SAccessRule
{
	std::string who;				// DMR ID, callsign, a pattern with '*' at the end, '*', or kAccessLink; upper case
	std::string mode = "*";			// protocol names with a comma or blank between, or '*'
	std::string modules = "*";		// letters (and '-' for private calls), or '*'; upper case
	EAccess listen = EAccess::yes;
	EAccess talk = EAccess::yes;
	std::time_t from = 0;			// UTC, 0 = open
	std::time_t until = 0;			// UTC, exclusive, 0 = open
	SAccessNet ip;					// the address or network of its link
	uint32_t id = 0;				// who when it is a whole ID; CAccessRules::Add sets it
};

// a row of the rules' table in a database (CredentialStore.h), as the text of its columns; an
// empty field but who is as if the key were missing in urfd.ini
struct SAccessRow
{
	std::string who, mode, modules, listen, talk, from, until;
	std::string id;		// for the log
	std::string ip = "";

	bool operator==(const SAccessRow &o) const
	{
		return id == o.id && who == o.who && mode == o.mode && modules == o.modules && listen == o.listen && talk == o.talk && from == o.from && until == o.until && ip == o.ip;
	}
};

struct SAccessWho
{
	uint32_t dmrid;				// 0 = not known
	std::string callsign;		// "" = not known
	bool guessed = false;		// the ID is one of the callsign's, the station did not send it
};

class CAccessRules
{
public:
	// normalises the rule; at the same exactness the earlier one wins
	void Add(const SAccessRule &rule);
	// hasId: whether an ID belongs to the station's callsign. A rule for that ID counts too,
	// after one for the ID that the station sent and one for its callsign.
	// address: of its link, as text; without one no rule with ip= counts
	const SAccessRule *Find(const SAccessWho &who, const std::string &mode, char module, std::time_t now, const std::function<bool(uint32_t)> &hasId = nullptr, const std::string &address = "") const;
	// the rule for links: by mode before modules; nullptr: none, a link may do everything then
	const SAccessRule *FindLink(const std::string &mode, char module, std::time_t now) const;
	bool HasLinks() const { return !m_Links.empty(); }
	size_t Size() const { return m_Rules.size() + m_Links.size(); }

private:
	std::vector<SAccessRule> m_Rules, m_Links;
};

// "N0CALL; ip=192.0.2.0/24; mode=M17; modules=ST; listen=yes; talk=no; from=2027-01-01; until=2027-01-10T18:00"
// false and err when the text is no rule
bool ParseAccessRule(const std::string &text, SAccessRule &rule, std::string &err);

// the same for a row
bool ParseAccessRow(const SAccessRow &row, SAccessRule &rule, std::string &err);

// what is wrong (err of the two above) without the quoted text of the rule, which may name a station
std::string AccessReason(std::string err);

// UTC, "YYYY-MM-DD[THH:MM[:SS]]", a blank instead of the 'T' too
bool ParseAccessTime(const std::string &text, std::time_t &time);
