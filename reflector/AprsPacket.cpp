// AprsPacket -- the APRS-IS lines urfd sends, as plain formatting without state
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

#include "AprsPacket.h"

// degrees and minutes with two decimals, then the hemisphere; with ambiguity the
// field the position is in (the minutes cut, not rounded), its digits blanked
static std::string Coordinate(double v, int degDigits, char pos, char neg, unsigned level)
{
	if (!std::isfinite(v))
		v = 0.0;
	const char hemisphere = (v < 0.0) ? neg : pos;
	const double a = std::min(std::fabs(v), 180.0) * 6000.0;	// hundredths of a minute
	const long total = level ? long(std::floor(a + 1e-6)) : std::lround(a);
	char buf[48];
	snprintf(buf, sizeof(buf), "%0*ld%02ld.%02ld%c", degDigits, total / 6000, (total % 6000) / 100, total % 100, hemisphere);
	std::string s(buf);
	// the digits from the right: hundredths, tenths, minutes, tens of minutes
	const size_t n = s.size();
	const size_t digits[] = { n - 2, n - 3, n - 5, n - 6 };
	for (unsigned i = 0; i < level && i < 4; i++)
		s[digits[i]] = ' ';
	return s;
}

std::string AprsLat(double lat, unsigned level)
{
	return Coordinate(lat, 2, 'N', 'S', level);
}

std::string AprsLon(double lon, unsigned level)
{
	return Coordinate(lon, 3, 'E', 'W', level);
}

std::string AprsSource(const std::string &callsign, unsigned ssid)
{
	std::string cs;
	for (char c : callsign)
		if (' ' != c)
			cs += char(std::toupper((unsigned char)c));
	std::string base = cs;
	const auto dash = cs.find('-');
	if (std::string::npos != dash)
	{
		base = cs.substr(0, dash);
		const std::string s = cs.substr(dash + 1);
		if (s.empty() || s.size() > 2 || !std::isdigit((unsigned char)s[0]) || !std::isdigit((unsigned char)s.back()))
			return "";
		ssid = unsigned(std::stoul(s));
		if (ssid > 15)
			return "";
	}
	if (base.empty() || base.size() > 6 || ssid > 15)
		return "";
	bool letter = false, digit = false;
	for (char c : base)
	{
		if (std::isupper((unsigned char)c))
			letter = true;
		else if (std::isdigit((unsigned char)c))
			digit = true;
		else
			return "";
	}
	if (!letter || !digit)
		return "";
	return ssid ? base + "-" + std::to_string(ssid) : base;
}

// at most 43 characters, a control character (a line break above all) as a space
static std::string Comment(const std::string &comment)
{
	std::string c = comment.substr(0, APRS_COMMENT_LEN);
	for (auto &ch : c)
		if (std::iscntrl((unsigned char)ch))
			ch = ' ';
	return c;
}

std::string AprsPosition(const std::string &src, double lat, double lon, unsigned level, const std::string &comment)
{
	return src + ">" APRS_TOCALL ",TCPIP*:!" + AprsLat(lat, level) + "/" + AprsLon(lon, level) + "[" + Comment(comment);
}

std::string AprsMotion(std::optional<double> speed, std::optional<unsigned> course, std::optional<double> altitude)
{
	std::string s;
	char buf[32];
	if (speed && *speed >= 0.0)
	{
		const unsigned degrees = course ? (*course ? *course : 360) : 0;
		snprintf(buf, sizeof(buf), "%03u/%03u", degrees, unsigned(std::min(*speed * 3600.0 / 1852.0, 999.0)));
		s += buf;
	}
	if (altitude)
	{
		snprintf(buf, sizeof(buf), "/A=%06ld", long(std::clamp(*altitude / 0.3048, -99999.0, 999999.0)));
		s += buf;
	}
	return s;
}

double AprsSent(double v, unsigned level)
{
	static const double fields[] = { 1, 10, 100, 1000, 6000 };	// hundredths of a minute
	const double field = fields[std::min(level, 4u)], a = std::fabs(v) * 6000.0;
	const double sent = (level ? (std::floor((a + 1e-6) / field) + 0.5) * field : double(std::lround(a))) / 6000.0;
	return v < 0.0 ? -sent : sent;
}

// a callsign of the header: 1 to 9 letters, digits and '-'
static bool HeaderCall(const std::string &s)
{
	if (s.empty() || s.size() > 9)
		return false;
	for (char c : s)
		if (!std::isalnum((unsigned char)c) && '-' != c)
			return false;
	return true;
}

std::string AprsPassThrough(const std::string &gpsa)
{
	std::string line(gpsa);
	while (!line.empty() && ('\r' == line.back() || '\n' == line.back()))
		line.pop_back();
	const auto colon = line.find(':');
	if (std::string::npos == colon || colon + 1 >= line.size())
		return "";
	const std::string header = line.substr(0, colon), info = line.substr(colon + 1);
	for (char c : line)
		if (std::iscntrl((unsigned char)c))
			return "";	// one line, nothing else on APRS-IS
	const auto gt = header.find('>');
	if (std::string::npos == gt)
		return "";
	const std::string src = header.substr(0, gt);
	const std::string dest = header.substr(gt + 1, header.find(',', gt) == std::string::npos ? std::string::npos : header.find(',', gt) - gt - 1);
	if (!HeaderCall(src) || !HeaderCall(dest))
		return "";
	return src + ">" + dest + ",TCPIP*:" + info;
}

std::string AprsObject(const std::string &src, const std::string &name, time_t now, double lat, double lon, const std::string &comment)
{
	std::string n = name.substr(0, 9);
	n.resize(9, ' ');
	struct tm t;
	gmtime_r(&now, &t);
	char stamp[32];
	snprintf(stamp, sizeof(stamp), "%02d%02d%02d", t.tm_mday % 100, t.tm_hour % 100, t.tm_min % 100);
	return src + ">" APRS_TOCALL ",TCPIP*:;" + n + "*" + stamp + "z" + AprsLat(lat, 0) + "\\" + AprsLon(lon, 0) + "&" + Comment(comment);
}
