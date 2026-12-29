// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later

#include <algorithm>
#include <cctype>

#include "AprsMessages.h"
#include "AprsPacket.h"

static constexpr int64_t kHere = 600;		// seconds without Here until nothing is asked for any more
static constexpr int64_t kRemembered = 1800;	// one that comes again within it is the same
static constexpr int64_t kUnnumbered = 300;	// without a number to tell it by
// so often a radio gets one that it does not confirm, and the pause between
static constexpr unsigned kDeliveries = 3;
static constexpr int64_t kDeliverAgain = 60;
static constexpr int64_t kWaits = 600;		// for the radio
static constexpr size_t kMaxWaiting = 10;	// for a radio, and of a radio
static constexpr size_t kMaxIn = 1000;
static constexpr size_t kMaxFilter = 480;	// a line has 512 characters
static constexpr int64_t kRetry[] = { 30, 60, 120, 120 };	// after each try; then it is given up

static std::string Packet(const std::string &from, const std::string &to, const std::string &text)
{
	return from + ">" APRS_TOCALL ",TCPIP*::" + to + std::string(9 - to.size(), ' ') + ":" + text;
}

// "N0CALL", "N0CALL-9", "WXBOT": letters and digits, then up to two behind a '-'
static bool IsAddress(const std::string &s)
{
	const size_t dash = s.find('-');
	const size_t base = std::min(dash, s.size());
	if (s.size() > 9 || base < 3 || (std::string::npos != dash && (s.size() == dash + 1 || s.size() > dash + 3)))
		return false;
	for (size_t i = 0; i < s.size(); i++)
		if (i != dash && !std::isupper((unsigned char)s[i]) && !std::isdigit((unsigned char)s[i]))
			return false;
	return std::any_of(s.begin(), s.begin() + base, [](unsigned char c) { return std::isupper(c); });
}

// what a message may have: ASCII without '|', '~' and '{'
static std::string ToAprs(const std::string &utf8)
{
	static const std::pair<const char *, const char *> kLetters[] = {
		{ "\xC3\xA4", "ae" }, { "\xC3\xB6", "oe" }, { "\xC3\xBC", "ue" }, { "\xC3\x9F", "ss" },
		{ "\xC3\x84", "Ae" }, { "\xC3\x96", "Oe" }, { "\xC3\x9C", "Ue" } };
	std::string out;
	for (size_t i = 0; i < utf8.size(); )
	{
		const unsigned char c = utf8[i];
		if (c < 0x80)
		{
			out += (c < 0x20 || 0x7F == c) ? ' ' : ('|' == c || '~' == c || '{' == c) ? '?' : char(c);
			i++;
			continue;
		}
		const auto *letter = std::find_if(std::begin(kLetters), std::end(kLetters), [&](const auto &l) { return 0 == utf8.compare(i, 2, l.first); });
		out += (std::end(kLetters) == letter) ? "?" : letter->second;
		for (i++; i < utf8.size() && 0x80 == ((unsigned char)utf8[i] & 0xC0); i++)
			;
	}
	return out;
}

// what a radio gets: printable, and valid UTF-8 or none
static std::string FromAprs(const std::string &s)
{
	bool good = true;
	for (size_t i = 0; i < s.size() && good; )
	{
		const unsigned char c = s[i++];
		int more = c < 0x80 ? 0 : (c >= 0xC2 && c < 0xE0) ? 1 : 0xE0 == (c & 0xF0) ? 2 : (c >= 0xF0 && c < 0xF5) ? 3 : -1;
		good = more >= 0;
		for (; more > 0 && good; more--)
			good = i < s.size() && 0x80 == ((unsigned char)s[i++] & 0xC0);
	}
	std::string out;
	for (const unsigned char c : s)
		out += (c < 0x20 || 0x7F == c) ? ' ' : (c >= 0x80 && !good) ? '?' : char(c);
	return out;
}

static std::string Trimmed(const std::string &s)
{
	const size_t begin = s.find_first_not_of(" \t\r\n");
	return std::string::npos == begin ? "" : s.substr(begin, s.find_last_not_of(" \t\r\n") - begin + 1);
}

////////////////////////////////////////////////////////////////////////////////////////
// the radios

void CAprsMessages::Here(const void *where, uint32_t id, const std::string &source, int64_t now)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Here[{ where, id }] = { source, now };
}

void CAprsMessages::Gone(const void *where, uint32_t id)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Here.erase({ where, id });
}

void CAprsMessages::Cancel(uint32_t id)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Out.erase(std::remove_if(m_Out.begin(), m_Out.end(), [id](const SOut &o) { return o.id == id; }), m_Out.end());
}

void CAprsMessages::Clear(void)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Here.clear();
	m_Out.clear();
	m_In.clear();
	m_Acks.clear();
}

std::vector<CAprsMessages::Radio> CAprsMessages::Find(const std::string &source, int64_t now) const
{
	std::vector<Radio> radios;
	for (const auto &h : m_Here)
		if (h.second.source == source && now - h.second.heard < kHere)
			radios.push_back(h.first);
	return radios;
}

std::string CAprsMessages::Filter(int64_t now)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	std::string filter;
	for (auto it = m_Here.begin(); it != m_Here.end(); )
	{
		if (now - it->second.heard >= kHere)
		{
			it = m_Here.erase(it);
			continue;
		}
		// the server also has messages for the stations whose positions it got from here
		const std::string call = "/" + it->second.source;
		if (filter.size() + call.size() < kMaxFilter && std::string::npos == (filter + "/").find(call + "/"))
			filter += call;
		++it;
	}
	return filter.empty() ? "" : "g" + filter;
}

////////////////////////////////////////////////////////////////////////////////////////
// from the radio

std::optional<std::string> CAprsMessages::Send(uint32_t id, const std::string &source, const std::string &utf8, int64_t now)
{
	const std::string all = Trimmed(utf8);
	const auto refused = [&](const std::string &why) { return std::optional<std::string>(why); };
	const size_t end = std::min(all.find_first_of(" \t\r\n"), all.size());
	std::string typed = all.substr(0, end);
	if (!typed.empty() && ':' == typed.back())
		typed.pop_back();
	std::string to = typed;
	std::transform(to.begin(), to.end(), to.begin(), [](unsigned char c) { return char(std::toupper(c)); });
	// a callsign has a digit; a name without one (WXBOT) counts only in capitals, else it is a word
	const bool digit = std::any_of(to.begin(), to.begin() + std::min(to.find('-'), to.size()), [](unsigned char c) { return std::isdigit(c); });
	if (!IsAddress(to) || (!digit && to != typed))
		return std::nullopt;
	std::string text = Trimmed(ToAprs(all.substr(end)));
	if (text.empty())
		return refused("No text for " + to);
	if (source.empty())
		return refused("Not sent, your APRS is off. APRS ON switches it on");

	std::vector<std::string> parts;
	while (!text.empty())
	{
		size_t n = text.size();
		if (n > kAprsMessage)
		{
			n = text.rfind(' ', kAprsMessage);
			if (std::string::npos == n || 0 == n)
				n = kAprsMessage;
		}
		parts.push_back(Trimmed(text.substr(0, n)));
		text = Trimmed(text.substr(n));
	}
	if (parts.size() > kAprsMessageParts)
		return refused("Too long, up to " + std::to_string(kAprsMessageParts) + " x " + std::to_string(kAprsMessage) + " characters");

	std::lock_guard<std::mutex> lock(m_Mutex);
	// the server does not send back what came from here
	if (!Find(to, now).empty())
	{
		for (const auto &part : parts)
			if (!Receive(source, to, "", part, now, true))
				return refused("Too many messages wait");
		return "";
	}
	if (size_t(std::count_if(m_Out.begin(), m_Out.end(), [id](const SOut &o) { return o.id == id; })) + parts.size() > kMaxWaiting)
		return refused("Too many messages wait");
	for (const auto &part : parts)
	{
		m_Number = m_Number % 99999 + 1;
		const std::string number = std::to_string(m_Number);
		m_Out.push_back({ id, source, to, number, Packet(source, to, part + "{" + number), 0, now });
	}
	return "";
}

std::vector<std::string> CAprsMessages::Due(int64_t now)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	std::vector<std::string> out;
	out.swap(m_Acks);
	for (auto it = m_Out.begin(); it != m_Out.end(); )
	{
		if (now < it->next)
			++it;
		else if (it->tries > std::size(kRetry) - 1)
			it = m_Out.erase(it);
		else
		{
			out.push_back(it->packet);
			it->next = now + kRetry[it->tries++];
			++it;
		}
	}
	return out;
}

////////////////////////////////////////////////////////////////////////////////////////
// from the server

void CAprsMessages::Line(const std::string &raw, int64_t now)
{
	std::string line = raw;
	while (!line.empty() && ('\r' == line.back() || '\n' == line.back()))
		line.pop_back();
	// SRC>DEST,PATH::ADDRESSEE:text{number
	const size_t gt = line.find('>'), colon = line.find(':');
	if (line.empty() || '#' == line[0] || std::string::npos == gt || std::string::npos == colon || gt > colon || 0 == gt || gt > 9
		|| line.size() < colon + 12 || ':' != line[colon + 1] || ':' != line[colon + 11])
		return;
	const std::string from = line.substr(0, gt), to = Trimmed(line.substr(colon + 2, 9));
	std::string text = line.substr(colon + 12);

	std::lock_guard<std::mutex> lock(m_Mutex);
	const auto acknowledged = [&](const std::string &number)
	{
		m_Out.erase(std::remove_if(m_Out.begin(), m_Out.end(), [&](const SOut &o) { return o.from == to && o.to == from && o.number == number; }), m_Out.end());
	};
	if (0 == text.compare(0, 3, "ack") || 0 == text.compare(0, 3, "rej"))
	{
		const std::string number = Trimmed(text.substr(3, text.find('}') - 3));
		if (!number.empty() && number.size() <= 5 && std::all_of(number.begin(), number.end(), [](unsigned char c) { return std::isalnum(c); }))
			return acknowledged(number);
	}
	std::string number;
	if (const size_t brace = text.rfind('{'); std::string::npos != brace && text.size() - brace <= 6)
	{
		// "{MM}AA": AA acknowledges one of ours, the answer has all of it (replyacks.txt)
		number = Trimmed(text.substr(brace + 1));
		text.resize(brace);
		if (const size_t reply = number.find('}'); std::string::npos != reply && reply + 1 < number.size())
			acknowledged(number.substr(reply + 1));
	}
	Receive(from, to, number, text, now);
}

bool CAprsMessages::Receive(const std::string &from, const std::string &to, const std::string &number, const std::string &raw, int64_t now, bool local)
{
	const auto radios = Find(to, now);
	const std::string text = Trimmed(FromAprs(raw));
	if (radios.empty() || text.empty())
		return true;
	m_In.erase(std::remove_if(m_In.begin(), m_In.end(), [&](const SIn &m) { return now - m.came >= (m.number.empty() ? kUnnumbered : kRemembered); }), m_In.end());
	const SIn *same = nullptr;
	for (const auto &m : m_In)
		if (!local && m.from == from && m.to == to && m.number == number && m.text == text && (!same || SIn::done == m.state))
			same = &m;
	if (same)
	{
		// again as our acknowledgement did not get there, or no radio had it yet
		if (SIn::done == same->state)
			Acknowledge(*same);
		return true;
	}
	bool taken = false;
	const uint64_t message = m_Key + 1;
	for (const auto &radio : radios)
		if (m_In.size() < kMaxIn && size_t(std::count_if(m_In.begin(), m_In.end(), [&](const SIn &m) { return m.radio == radio && SIn::done != m.state; })) < kMaxWaiting)
		{
			m_In.push_back({ ++m_Key, message, radio, from, to, number, text, SIn::waiting, now });
			taken = true;
		}
	return taken;
}

void CAprsMessages::Acknowledge(const SIn &m)
{
	if (!m.number.empty())
		m_Acks.push_back(Packet(m.to, m.from, "ack" + m.number));
}

std::optional<CAprsMessages::SText> CAprsMessages::Take(const void *where, uint32_t id, int64_t now)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_In.erase(std::remove_if(m_In.begin(), m_In.end(), [&](const SIn &m) { return SIn::waiting == m.state && now - m.came >= kWaits; }), m_In.end());
	const auto it = std::find_if(m_In.begin(), m_In.end(), [&](const SIn &m) { return m.radio == Radio(where, id) && SIn::waiting == m.state && now >= m.next; });
	if (it == m_In.end())
		return std::nullopt;
	it->state = SIn::taken;
	return SText { it->key, it->from, it->text };
}

void CAprsMessages::Done(uint64_t key, bool confirmed, int64_t now)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	const auto it = std::find_if(m_In.begin(), m_In.end(), [key](const SIn &m) { return m.key == key; });
	if (it == m_In.end())
		return;
	const bool other = std::any_of(m_In.begin(), m_In.end(), [&](const SIn &m) { return SIn::done == m.state && m.message == it->message; });
	if (!confirmed)
	{
		if (other || ++it->tries >= kDeliveries)
			m_In.erase(it);
		else
		{
			it->state = SIn::waiting;
			it->next = now + kDeliverAgain;
		}
		return;
	}
	it->state = SIn::done;
	if (!other)
		Acknowledge(*it);
}
