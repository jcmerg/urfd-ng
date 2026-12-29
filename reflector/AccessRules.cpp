// AccessRules -- which rule counts for a station
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include "AccessRules.h"
#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cstring>
#include <strings.h>
#include <tuple>
#include <utility>

static std::string Upper(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::toupper(c); });
	return s;
}

static std::string Trim(const std::string &s)
{
	const size_t a = s.find_first_not_of(" \t\r\n");
	return a == std::string::npos ? "" : s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

static bool IsDigits(const std::string &s)
{
	return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos;
}

// the callsign without a suffix after '-', '/', '.' or blank
static std::string BaseCall(const std::string &callsign)
{
	// at most three letters behind the last digit, as CCallsign::SetCallsign() leaves them
	const std::string base = Upper(callsign.substr(0, callsign.find_first_of("-/. ")));
	const size_t digit = base.find_last_of("0123456789");
	return digit == std::string::npos ? base : base.substr(0, digit + 4);
}

static constexpr int kWholeRank = 1000;	// more than any pattern's fixed characters

// 0 = no match, else the exactness: kWholeRank for the whole ID or callsign, one less for an ID
// that is the station's by its callsign, the number of fixed characters of a pattern plus one,
// 1 for '*'
static int WhoRank(const SAccessRule &rule, const SAccessWho &station, const std::string &base, const std::function<bool(uint32_t)> &hasId)
{
	const std::string &who = rule.who;
	if (rule.id)
	{
		if (rule.id == station.dmrid && !station.guessed)
			return kWholeRank;
		return hasId && !base.empty() && hasId(rule.id) ? kWholeRank - 1 : 0;
	}
	if (who == "*")
		return 1;
	if (who.back() == '*')
	{
		const std::string fixed = who.substr(0, who.size() - 1);
		const bool call = base.compare(0, fixed.size(), fixed) == 0 && !base.empty();
		const bool id = station.dmrid && std::to_string(station.dmrid).compare(0, fixed.size(), fixed) == 0;
		return call || id ? 1 + static_cast<int>(fixed.size()) : 0;
	}
	return !base.empty() && base == who ? kWholeRank : 0;
}

// an address as the 16 bytes of an IPv6 one, IPv4 as ::ffff:a.b.c.d
static bool ParseAddress(const std::string &text, std::array<uint8_t, 16> &out, bool &v4)
{
	out.fill(0);
	out[10] = out[11] = 0xff;
	v4 = 1 == inet_pton(AF_INET, text.c_str(), out.data() + 12);
	return v4 || 1 == inet_pton(AF_INET6, text.c_str(), out.data());
}

// "192.0.2.7", "192.0.2.0/24", "2001:db8:1:2::/64"
static bool ParseNet(const std::string &text, SAccessRule &r)
{
	const size_t slash = text.find('/');
	bool v4;
	if (!ParseAddress(text.substr(0, slash), r.net, v4))
		return false;
	r.bits = 128;
	if (slash == std::string::npos)
		return true;
	const std::string len = text.substr(slash + 1);
	const int most = v4 ? 32 : 128;
	if (!IsDigits(len) || len.size() > 3 || std::stoi(len) > most)
		return false;
	r.bits = 128 - most + std::stoi(len);
	return true;
}

static bool InNet(const SAccessRule &r, const std::array<uint8_t, 16> &address)
{
	const int bytes = r.bits / 8, rest = r.bits % 8;
	return 0 == memcmp(r.net.data(), address.data(), bytes) && (!rest || 0 == ((r.net[bytes] ^ address[bytes]) >> (8 - rest)));
}

static bool SameMode(const std::string &a, const std::string &b)
{
	return 0 == strcasecmp(a.c_str(), b.c_str());
}

// who may not listen may not talk either, and who needs a login to listen needs it to talk
static void ListenLimitsTalk(SAccessRule &r)
{
	if (r.listen == EAccess::no || (r.listen == EAccess::login && r.talk == EAccess::yes))
		r.talk = r.listen;
}

void CAccessRules::Add(const SAccessRule &rule)
{
	SAccessRule r = rule;
	r.who = r.who.find('*') == std::string::npos && !IsDigits(r.who) ? BaseCall(r.who) : Upper(r.who);
	r.id = IsDigits(r.who) ? static_cast<uint32_t>(std::stoul(r.who)) : 0;
	r.modules = Upper(r.modules);
	ListenLimitsTalk(r);
	m_Rules.push_back(r);
}

const SAccessRule *CAccessRules::Find(const SAccessWho &who, const std::string &mode, char module, std::time_t now, const std::function<bool(uint32_t)> &hasId, const std::string &address) const
{
	std::array<uint8_t, 16> from;
	bool v4;
	const bool known = ParseAddress(address, from, v4);
	const std::string base = BaseCall(who.callsign);
	const char mod = static_cast<char>(std::toupper(static_cast<unsigned char>(module)));
	const SAccessRule *best = nullptr;
	std::tuple<int, int, int, int> bestRank{ 0, 0, 0, 0 };
	for (const auto &r : m_Rules)
	{
		if ((r.from && now < r.from) || (r.until && now >= r.until))
			continue;
		if ((r.mode != "*" && !SameMode(r.mode, mode)) || (r.modules != "*" && r.modules.find(mod) == std::string::npos))
			continue;
		if (r.bits >= 0 && (!known || !InNet(r, from)))
			continue;
		const int w = WhoRank(r, who, base, hasId);
		if (!w)
			continue;
		const std::tuple<int, int, int, int> rank{ w, r.bits + 1, r.mode != "*", r.modules != "*" };
		if (rank > bestRank)	// not >=: the earlier rule stays
		{
			best = &r;
			bestRank = rank;
		}
	}
	return best;
}

static bool ParseWho(std::string &who, std::string &err)
{
	who = Upper(who);
	if (who.empty())
	{
		err = "no who";
		return false;
	}
	const size_t star = who.find('*');
	if (star != std::string::npos && (star != who.size() - 1))
	{
		err = "who \"" + who + "\": '*' only at the end";
		return false;
	}
	const std::string fixed = who.substr(0, who.size() - (star != std::string::npos));
	if (fixed.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != std::string::npos)
	{
		err = "who \"" + who + "\" is no ID, callsign or pattern";
		return false;
	}
	if (star == std::string::npos && IsDigits(who) && who.size() > 8)
	{
		err = "who \"" + who + "\" is no ID";
		return false;
	}
	return true;
}

static bool ParseAnswer(const std::string &key, const std::string &value, EAccess &answer, std::string &err)
{
	const std::string v = Upper(value);
	if (v == "YES")
		answer = EAccess::yes;
	else if (v == "NO")
		answer = EAccess::no;
	else if (v == "ASK")
		answer = EAccess::ask;
	else if (v == "LOGIN")
		answer = EAccess::login;
	else
	{
		err = key + " \"" + value + "\": " + "yes, no, ask or login";
		return false;
	}
	return true;
}

// one key=value of a rule; true when it is good
static bool SetField(SAccessRule &r, const std::string &name, const std::string &value, std::string &err)
{
	const std::string key = Upper(name);
	if (key == "LISTEN")
		return ParseAnswer("listen", value, r.listen, err);
	if (key == "TALK")
		return ParseAnswer("talk", value, r.talk, err);
	if (key == "IP")
	{
		if (ParseNet(value, r))
			return true;
		err = "ip \"" + value + "\" is no address or network";
		return false;
	}
	if (key == "MODE")
	{
		if (value.empty())
		{
			err = "mode is empty";
			return false;
		}
		r.mode = value;
		return true;
	}
	if (key == "MODULES")
	{
		r.modules = Upper(value);
		if (r.modules.empty() || (r.modules != "*" && r.modules.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ-") != std::string::npos))
		{
			err = "modules \"" + value + "\": letters, '-' or '*'";
			return false;
		}
		return true;
	}
	if (key == "FROM" || key == "UNTIL")
	{
		if (ParseAccessTime(value, key == "FROM" ? r.from : r.until))
			return true;
		err = (key == "FROM" ? "from \"" : "until \"") + value + "\" is no time";
		return false;
	}
	err = "unknown key \"" + name + "\"";
	return false;
}

bool ParseAccessRule(const std::string &text, SAccessRule &rule, std::string &err)
{
	SAccessRule r;
	size_t start = 0;
	bool first = true;
	while (start <= text.size())
	{
		size_t end = text.find(';', start);
		if (end == std::string::npos)
			end = text.size();
		const std::string part = Trim(text.substr(start, end - start));
		start = end + 1;
		if (first)
		{
			first = false;
			r.who = part;
			if (!ParseWho(r.who, err))
				return false;
			continue;
		}
		if (part.empty())
			continue;
		const size_t eq = part.find('=');
		if (eq == std::string::npos)
		{
			err = "\"" + part + "\" is no key=value";
			return false;
		}
		if (!SetField(r, Trim(part.substr(0, eq)), Trim(part.substr(eq + 1)), err))
			return false;
	}
	ListenLimitsTalk(r);
	rule = r;
	return true;
}

bool ParseAccessRow(const SAccessRow &row, SAccessRule &rule, std::string &err)
{
	SAccessRule r;
	r.who = Trim(row.who);
	if (!ParseWho(r.who, err))
		return false;
	const std::pair<const char *, const std::string &> fields[] = {
		{ "mode", row.mode }, { "modules", row.modules }, { "listen", row.listen }, { "talk", row.talk }, { "from", row.from }, { "until", row.until }, { "ip", row.ip } };
	for (const auto &[key, text] : fields)
	{
		const std::string value = Trim(text);
		if (!value.empty() && !SetField(r, key, value, err))
			return false;
	}
	ListenLimitsTalk(r);
	rule = r;
	return true;
}

std::string AccessReason(std::string err)
{
	const size_t open = err.find('"');
	if (open != std::string::npos)
	{
		const size_t start = open && err[open - 1] == ' ' ? open - 1 : open;
		err.erase(start, err.rfind('"') + 1 - start);
	}
	return err;
}

static bool Number(const std::string &s, size_t pos, size_t digits, int &value)
{
	if (pos + digits > s.size())
		return false;
	value = 0;
	for (size_t i = pos; i < pos + digits; i++)
	{
		if (!std::isdigit(static_cast<unsigned char>(s[i])))
			return false;
		value = value * 10 + (s[i] - '0');
	}
	return true;
}

bool ParseAccessTime(const std::string &text, std::time_t &time)
{
	int y, mo, d, h = 0, mi = 0, s = 0;
	if (!Number(text, 0, 4, y) || text.size() < 10 || text[4] != '-' || !Number(text, 5, 2, mo) || text[7] != '-' || !Number(text, 8, 2, d))
		return false;
	size_t len = 10;
	if (text.size() > 10)
	{
		if ((text[10] != 'T' && text[10] != ' ') || !Number(text, 11, 2, h) || text.size() < 16 || text[13] != ':' || !Number(text, 14, 2, mi))
			return false;
		len = 16;
		if (text.size() > 16)
		{
			if (text[16] != ':' || !Number(text, 17, 2, s))
				return false;
			len = 19;
		}
	}
	if (text.size() != len || mo < 1 || mo > 12 || d < 1 || h > 23 || mi > 59 || s > 59)
		return false;
	const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
	static const int days[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	if (d > days[mo - 1] + (mo == 2 && leap))
		return false;
	// days since 1970-01-01 of a civil date, without the C library's time zone
	const int yy = y - (mo <= 2);
	const int era = yy / 400;
	const int yoe = yy - era * 400;
	const int doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
	const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	const long long day = static_cast<long long>(era) * 146097 + doe - 719468;
	time = static_cast<std::time_t>(day * 86400 + h * 3600 + mi * 60 + s);
	return true;
}
