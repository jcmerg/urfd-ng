// AprsStations -- the settings of the stations that send their position to a number of [APRS],
// and what a radio is asked for (AprsStations.h)
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <stdexcept>

#include "AprsStations.h"
#include "ListFile.h"

static constexpr std::chrono::seconds kRegisteredTime { 10 };	// a registration again within it is the same one
static constexpr std::chrono::seconds kAnswerTime { 3 };		// the radio's answer to a request comes first
static constexpr std::chrono::seconds kBusyTime { 30 };

static std::string Trimmed(std::string s)
{
	CListFile::Trim(s);
	return s;
}

static std::string Upper(std::string s)
{
	for (auto &c : s)
		c = char(std::toupper((unsigned char)c));
	return s;
}

// nullopt: no number, or not in the range
static std::optional<unsigned> Number(const std::string &s, unsigned least, unsigned most)
{
	if (s.empty() || s.size() > 8 || !std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); }))
		return std::nullopt;
	const unsigned n = unsigned(std::stoul(s));
	return n < least || n > most ? std::nullopt : std::optional<unsigned>(n);
}

bool IsAprsText(const std::string &text)
{
	return text.size() <= kAprsText && std::all_of(text.begin(), text.end(), [](unsigned char c) { return c >= 0x20 && c < 0x7F && '|' != c && '~' != c; });
}

bool ParseAprsId(const std::string &line, uint32_t &id, SAprsSettings &settings, std::string &error)
{
	settings = SAprsSettings();
	size_t begin = 0;
	for (bool first = true; begin <= line.size(); first = false)
	{
		const size_t end = std::min(line.find(';', begin), line.size());
		const std::string part = Trimmed(line.substr(begin, end - begin));
		begin = end + 1;
		if (first)
		{
			const auto n = Number(part, 1, 0xFFFFFF);
			if (!n)
			{
				error = "'" + part + "' is no DMR ID";
				return false;
			}
			id = *n;
			continue;
		}
		if (part.empty())
			continue;
		const size_t eq = part.find('=');
		const std::string key = Upper(Trimmed(part.substr(0, eq)));
		const std::string value = (std::string::npos == eq) ? "" : Trimmed(part.substr(eq + 1));
		if (std::string::npos == eq && ("ON" == key || "OFF" == key))
			settings.on = ("ON" == key);
		else if ("INTERVAL" == key)
		{
			if (!(settings.interval = Number(value, kAprsMinInterval, kAprsMaxInterval)))
			{
				error = "interval is from 60 to 3600 seconds";
				return false;
			}
		}
		else if ("SSID" == key)
		{
			if (!(settings.ssid = Number(value, 0, 15)))
			{
				error = "ssid is from 0 to 15";
				return false;
			}
		}
		else if ("TEXT" == key)
		{
			if (!IsAprsText(value))
			{
				error = "text has up to " + std::to_string(kAprsText) + " characters of ASCII without | and ~";
				return false;
			}
			settings.text = value;
		}
		else
		{
			error = "'" + part + "' is not on, off, interval=, ssid= or text=";
			return false;
		}
	}
	return true;
}

////////////////////////////////////////////////////////////////////////////////////////
// aprs.dat: {"default":{..},"stations":{"1234567":{"station":{..},"admin":{..}}}}

static nlohmann::json ToJson(const SAprsSettings &s)
{
	nlohmann::json j = nlohmann::json::object();
	if (s.on)
		j["on"] = *s.on;
	if (s.interval)
		j["interval"] = *s.interval;
	if (s.ssid)
		j["ssid"] = *s.ssid;
	if (s.text)
		j["text"] = *s.text;
	return j;
}

// throws for what is not as ToJson has it
static SAprsSettings FromJson(const nlohmann::json &j)
{
	SAprsSettings s;
	if (j.contains("on"))
		s.on = j.at("on").get<bool>();
	const auto number = [&j](const char *key, unsigned least, unsigned most) -> std::optional<unsigned>
	{
		if (!j.contains(key))
			return std::nullopt;
		const auto n = Number(j.at(key).dump(), least, most);
		if (!n)
			throw std::runtime_error(std::string(key) + " is out of range");
		return n;
	};
	s.interval = number("interval", kAprsMinInterval, kAprsMaxInterval);
	s.ssid = number("ssid", 0, 15);
	if (j.contains("text"))
	{
		s.text = j.at("text").get<std::string>();
		if (!IsAprsText(*s.text))
			throw std::runtime_error("no valid text");
	}
	return s;
}

std::string CAprsStations::Load(const std::string &path)
{
	std::string content, error;
	SAprsSettings standard;
	std::map<uint32_t, SEntry> stations;
	if (ReadWholeFile(path, content))
	{
		try
		{
			const auto j = nlohmann::json::parse(content);
			standard = FromJson(j.at("default"));
			for (const auto &[id, entry] : j.at("stations").items())
			{
				const auto n = Number(id, 1, 0xFFFFFF);
				if (!n)
					throw std::runtime_error("no DMR ID");
				stations[*n] = { FromJson(entry.value("station", nlohmann::json::object())), FromJson(entry.value("admin", nlohmann::json::object())) };
			}
		}
		catch (const std::exception &)
		{
			error = "it is damaged";
		}
	}
	else if (ENOENT != errno)
		error = strerror(errno);

	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Path = path;
	m_Changed = false;
	m_Unreadable = !error.empty();
	m_AdminDefault = m_Unreadable ? SAprsSettings() : standard;
	m_Stations.clear();
	if (!m_Unreadable)
		m_Stations.swap(stations);
	return m_Unreadable ? "cannot read " + path + ": " + error + "; no station is sent to APRS-IS until it is put right or removed and urfd reads its configuration again" : "";
}

bool CAprsStations::IsReadable(void) const
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	return !m_Unreadable;
}

std::string CAprsStations::Save(void)
{
	std::lock_guard<std::mutex> file(m_FileMutex);
	nlohmann::json j;
	std::string path;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		if (!m_Changed || m_Unreadable)
			return "";
		m_Changed = false;
		path = m_Path;
		j["default"] = ToJson(m_AdminDefault);
		j["stations"] = nlohmann::json::object();
		for (const auto &[id, entry] : m_Stations)
		{
			auto &e = j["stations"][std::to_string(id)] = nlohmann::json::object();
			if (!entry.station.IsEmpty())
				e["station"] = ToJson(entry.station);
			if (!entry.admin.IsEmpty())
				e["admin"] = ToJson(entry.admin);
		}
	}
	const auto error = ReplaceFile(path, j.dump(1, '\t') + "\n", false);
	if (!error.empty())
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Changed = true;
	}
	return error;
}

////////////////////////////////////////////////////////////////////////////////////////
// settings

void CAprsStations::SetIni(const SAprsSettings &standard, std::map<uint32_t, SAprsSettings> stations)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_IniDefault = standard;
	m_Ini.swap(stations);
}

SAprsSettings CAprsStations::Default(void) const
{
	SAprsSettings s = m_AdminDefault;
	if (!s.on)
		s.on = m_IniDefault.on.value_or(true);
	if (!s.interval)
		s.interval = m_IniDefault.interval.value_or(300);
	return s;
}

CAprsStations::SStation CAprsStations::Find(uint32_t id) const
{
	const auto standard = Default();
	SStation s;
	s.on = *standard.on;
	s.interval = *standard.interval;
	const auto use = [&s](const SAprsSettings &set, EBy by)
	{
		if (set.on)
		{
			s.on = *set.on;
			s.onBy = by;
		}
		if (set.interval)
		{
			s.interval = *set.interval;
			s.intervalBy = by;
		}
		if (set.ssid)
		{
			s.ssid = set.ssid;
			s.ssidBy = by;
		}
		if (set.text)
		{
			s.text = *set.text;
			s.textBy = by;
		}
	};
	if (const auto it = m_Ini.find(id); it != m_Ini.end())
		use(it->second, EBy::ini);
	if (const auto it = m_Stations.find(id); it != m_Stations.end())
	{
		use(it->second.admin, EBy::admin);
		use(it->second.station, EBy::station);
	}
	if (m_Unreadable)
		s.on = false;
	return s;
}

CAprsStations::SStation CAprsStations::Get(uint32_t id) const
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	return Find(id);
}

std::vector<uint32_t> CAprsStations::Off(bool &unknown) const
{
	std::vector<uint32_t> ids;
	std::lock_guard<std::mutex> lock(m_Mutex);
	unknown = m_Unreadable;
	const auto add = [&](uint32_t id)
	{
		const auto s = Find(id);
		if (!s.on && EBy::standard != s.onBy)
			ids.push_back(id);
	};
	for (const auto &s : m_Stations)
		add(s.first);
	for (const auto &s : m_Ini)
		if (!m_Stations.count(s.first))
			add(s.first);
	return ids;
}

std::string CAprsStations::Change(void)
{
	if (m_Unreadable)
		return "aprs.dat cannot be read, see the log";
	m_Changed = true;
	return "";
}

std::string CAprsStations::SetAdmin(uint32_t id, const SAprsSettings &settings)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	const auto error = Change();
	if (!error.empty())
		return error;
	auto &entry = m_Stations[id];
	entry.admin = settings;
	// the later one counts, but nobody lifts the station's own "off"
	const bool off = entry.station.on && !*entry.station.on;
	entry.station = SAprsSettings();
	if (off)
		entry.station.on = false;
	if (entry.admin.IsEmpty() && entry.station.IsEmpty())
		m_Stations.erase(id);
	return "";
}

std::string CAprsStations::SetDefault(const SAprsSettings &settings)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	const auto error = Change();
	if (error.empty())
	{
		m_AdminDefault.on = settings.on;
		m_AdminDefault.interval = settings.interval;
	}
	return error;
}

static const char *ByName(CAprsStations::EBy by)
{
	switch (by)
	{
	case CAprsStations::EBy::station:  return "station";
	case CAprsStations::EBy::admin:    return "admin";
	case CAprsStations::EBy::ini:      return "ini";
	case CAprsStations::EBy::standard: break;
	}
	return "default";
}

nlohmann::json CAprsStations::List(void) const
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	nlohmann::json j;
	const auto standard = Default();
	j["default"] = { { "on", *standard.on }, { "on_by", m_AdminDefault.on ? "admin" : "ini" },
		{ "interval", *standard.interval }, { "interval_by", m_AdminDefault.interval ? "admin" : "ini" } };
	j["readable"] = !m_Unreadable;
	j["stations"] = nlohmann::json::array();
	std::map<uint32_t, bool> ids;	// whether the admin page set something
	for (const auto &s : m_Ini)
		ids[s.first] = false;
	for (const auto &s : m_Stations)
		ids[s.first] = !s.second.admin.IsEmpty();
	for (const auto &[id, admin] : ids)
	{
		const auto s = Find(id);
		j["stations"].push_back({ { "dmrid", id }, { "on", s.on }, { "on_by", ByName(s.onBy) }, { "interval", s.interval }, { "interval_by", ByName(s.intervalBy) },
			{ "ssid", s.ssid ? nlohmann::json(*s.ssid) : nlohmann::json(nullptr) }, { "ssid_by", ByName(s.ssidBy) },
			{ "text", s.text }, { "text_by", ByName(s.textBy) }, { "admin", admin } });
	}
	return j;
}

////////////////////////////////////////////////////////////////////////////////////////
// commands by text

std::string CAprsStations::Help(void)
{
	return "APRS, APRS ON, APRS OFF, APRS INT 1-60 (minutes), APRS SSID 0-15, APRS TXT <text>, APRS RESET";
}

std::optional<std::string> CAprsStations::Command(uint32_t id, const std::string &text, const std::string &call, const std::string &reflector)
{
	// the first word, the next one, and the rest as it was written
	const auto word = [](std::string &rest)
	{
		const size_t end = std::min(rest.find_first_of(" \t\r\n"), rest.size());
		const auto w = Upper(rest.substr(0, end));
		rest = Trimmed(rest.substr(end));
		return w;
	};
	std::string rest = text;
	const size_t begin = rest.find_first_not_of(" \t\r\n");
	rest.erase(0, std::min(begin, rest.size()));
	while (!rest.empty() && std::isspace((unsigned char)rest.back()))
		rest.pop_back();
	if ("APRS" != word(rest))
		return std::nullopt;

	SAprsSettings set;
	bool reset = false;
	const std::string what = word(rest);
	if (("ON" == what || "OFF" == what) && rest.empty())
		set.on = ("ON" == what);
	else if ("INT" == what)
	{
		const auto minutes = Number(rest, 1, 60);
		if (!minutes)
			return "APRS INT: 1 to 60 minutes";
		set.interval = 60 * *minutes;
	}
	else if ("SSID" == what)
	{
		if (!(set.ssid = Number(rest, 0, 15)))
			return "APRS SSID: 0 to 15";
	}
	else if ("TXT" == what)
	{
		if (!IsAprsText(rest))
			return "APRS TXT: up to " + std::to_string(kAprsText) + " characters of ASCII without | and ~";
		set.text = rest;
	}
	else if ("RESET" == what && rest.empty())
		reset = true;
	else if (!what.empty())
		return Help();

	std::lock_guard<std::mutex> lock(m_Mutex);
	if (!set.IsEmpty())
	{
		if (!Change().empty())
			return "Not changed, please ask the operator";
		auto &own = m_Stations[id].station;
		if (set.on)
			own.on = set.on;
		if (set.interval)
			own.interval = set.interval;
		if (set.ssid)
			own.ssid = set.ssid;
		if (set.text)
			own.text = set.text;
	}
	// what it set itself goes, that of the admin page and urfd.ini stays
	if (const auto it = m_Stations.find(id); reset && it != m_Stations.end())
	{
		if (!Change().empty())
			return "Not changed, please ask the operator";
		it->second.station = SAprsSettings();
		if (it->second.admin.IsEmpty())
			m_Stations.erase(it);
	}
	const auto s = Find(id);
	if (!s.on)
		return "APRS off";
	if (call.empty())
		return "Your callsign does not fit APRS, nothing goes there";
	const std::string base = call.substr(0, call.find('-'));
	const std::string source = !s.ssid ? call : *s.ssid ? base + "-" + std::to_string(*s.ssid) : base;
	return "APRS on, every " + std::to_string(s.interval / 60) + " min, " + source + ", " + (s.text.empty() ? "via " + reflector : s.text);
}

////////////////////////////////////////////////////////////////////////////////////////
// one radio

bool CAprsRadio::Registered(DmrClock::time_point now)
{
	// again as our answer has not come yet; else it was repeated although it was answered
	if (m_Registered && now - *m_Registered < kRegisteredTime)
		return false;
	m_Registered = now;
	m_Awake = m_Acknowledge = true;
	m_Runs = m_Again = false;
	m_NotBefore = now;
	return true;
}

void CAprsRadio::SwitchedOff(void)
{
	m_Awake = m_Acknowledge = m_Runs = false;
	m_Registered.reset();
}

bool CAprsRadio::Refused(void)
{
	if (!m_Interval || !m_Awake)
		return m_Awake;
	m_Interval = 0;
	if (m_Again)
		m_Awake = m_Runs = false;	// until it registers again
	else
		m_Again = m_Runs = true;	// most likely it still reports as it was asked to before: stop, and again
	return m_Awake;
}

void CAprsRadio::Reported(void)
{
	m_Awake = m_Runs = true;
}

CAprsRadio::ESend CAprsRadio::Next(bool on, unsigned interval, DmrClock::time_point now)
{
	if (ESend::nothing != m_Sending || now < m_NotBefore)
		return ESend::nothing;
	if (m_Acknowledge)
		m_Sending = ESend::registered;
	else if (!m_Awake)
		return ESend::nothing;
	else if (m_Runs && (!on || interval != m_Interval))
		m_Sending = ESend::stop;
	else if (!m_Runs && on)
	{
		m_Interval = interval;
		m_Sending = ESend::start;
	}
	return m_Sending;
}

void CAprsRadio::Ended(EDmrEnd end, DmrClock::time_point now)
{
	const auto sent = m_Sending;
	m_Sending = ESend::nothing;
	m_NotBefore = now + (ESend::registered == sent ? std::chrono::seconds(0) : kAnswerTime);
	if (EDmrEnd::confirmed != end)
	{
		// not there any more: it registers, or its next report comes
		m_Awake = m_Acknowledge = false;
		m_Registered.reset();
	}
	else if (ESend::registered == sent)
		m_Acknowledge = false;
	else
		m_Runs = (ESend::start == sent);
}

void CAprsRadio::Busy(DmrClock::time_point now)
{
	m_Sending = ESend::nothing;
	m_NotBefore = now + kBusyTime;
}
