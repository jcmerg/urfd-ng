// ServiceMessage -- a program's settings and what goes over its connection
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include "ServiceMessage.h"
#include <algorithm>
#include <cctype>
#include <regex>

static constexpr std::pair<const char *, bool SService::*> kRights[] = {
	{ "text", &SService::text }, { "voice", &SService::voice }, { "announce", &SService::announce }, { "listen", &SService::listen },
	{ "position", &SService::position }, { "access", &SService::access }, { "credentials", &SService::credentials } };

std::vector<std::string> SService::Allow(void) const
{
	std::vector<std::string> names;
	for (const auto &[name, right] : kRights)
		if (this->*right)
			names.push_back(name);
	return names;
}

////////////////////////////////////////////////////////////////////////////////////////
// the section

static std::string Upper(std::string s)
{
	for (auto &c : s)
		c = char(std::toupper((unsigned char)c));
	return s;
}

static std::vector<std::string> Split(const std::string &list)
{
	std::vector<std::string> out;
	std::string cur;
	for (const char c : list + ",")
	{
		if (',' != c && ' ' != c && '\t' != c)
			cur += c;
		else if (!cur.empty())
		{
			out.push_back(cur);
			cur.clear();
		}
	}
	return out;
}

// a decimal number up to max, 0 when it is none
static uint32_t Number(const std::string &s, uint32_t max)
{
	if (s.empty() || s.size() > 8 || std::string::npos != s.find_first_not_of("0123456789"))
		return 0;
	const auto n = std::stoul(s);
	return n <= max ? uint32_t(n) : 0;
}

std::vector<uint32_t> ParseNumbers(const std::string &list, ServiceRemarks &errors)
{
	std::vector<uint32_t> numbers;
	for (const auto &n : Split(list))
	{
		const uint32_t number = Number(n, 0xffffff);
		if (!number)
			errors.emplace_back("Numbers", "Numbers: " + n + " is no DMR ID");
		else if ((number >= 4000 && number <= 4026) || 9990 == number)
			errors.emplace_back("Numbers", "Numbers: " + n + " has a meaning of its own (4000 to 4026, 9990)");
		else if (numbers.end() == std::find(numbers.begin(), numbers.end(), number))
			numbers.push_back(number);
	}
	return numbers;
}

bool IsServiceKey(const std::string &key)
{
	for (const char *k : { "Token", "Numbers", "Name", "Allow", "Links", "Rate", "Calls", "Modules", "Callsign" })
		if (key == k)
			return true;
	return false;
}

bool IsServiceId(const std::string &id)
{
	return !id.empty() && std::all_of(id.begin(), id.end(), [](unsigned char c) { return std::isalnum(c) || '-' == c || '_' == c; });
}

// what is wrong with a name: it becomes a private destination of M17, so it must not be what
// is one already (CM17Protocol::PrivateDestination) or what stays on the module
static std::string NameError(const std::string &name)
{
	static const std::regex station("^[0-9]?[A-Z]+[0-9][A-Z0-9]*$", std::regex::extended);
	static const std::regex reflector("^(M17|(URF|XLX|XRF|DCS|REF)[A-Z0-9]{3}[A-Z]?)$", std::regex::extended);
	if (name.empty() || name.size() > 7 || !std::all_of(name.begin(), name.end(), [](unsigned char c) { return std::isalnum(c); })
		|| std::none_of(name.begin(), name.end(), [](unsigned char c) { return std::isalpha(c); }))
		return "1 to 7 letters and digits, a letter among them";
	if ("ALL" == name || "ECHO" == name || "PARROT" == name)
		return name + " has a meaning of its own";
	if (std::regex_match(name, station))
		return name + " looks like a callsign";
	if (std::regex_match(name, reflector))
		return name + " looks like a reflector";
	return "";
}

bool ParseService(const std::string &id, const ServiceKeys &keys, const std::string &modules, SService &service, ServiceRemarks &errors, ServiceRemarks &warnings)
{
	service = SService();
	service.id = id;
	errors.clear();
	warnings.clear();
	const auto has = [&](const char *key) { return keys.count(key) > 0; };
	const auto get = [&](const char *key) { const auto it = keys.find(key); return it == keys.end() ? std::string() : it->second; };

	service.token = get("Token");
	if (service.token.size() < 16)
		errors.emplace_back(has("Token") ? "Token" : "", "Token: at least 16 characters");

	for (auto right : Split(get("Allow")))
	{
		for (auto &c : right)
			c = char(std::tolower((unsigned char)c));
		const auto it = std::find_if(std::begin(kRights), std::end(kRights), [&](const auto &r) { return right == r.first; });
		if (std::end(kRights) == it)
			errors.emplace_back("Allow", "Allow: unknown right " + right);
		else
			service.*(it->second) = true;
	}
	if (Split(get("Allow")).empty())
		errors.emplace_back(has("Allow") ? "Allow" : "", "Allow: text, voice, announce, listen, position, access or credentials");

	service.numbers = ParseNumbers(get("Numbers"), errors);
	if (has("Name"))
	{
		service.name = Upper(get("Name"));
		const std::string err = NameError(service.name);
		if (!err.empty())
			errors.emplace_back("Name", "Name: " + err);
	}
	if (has("Callsign"))
	{
		static const std::regex callsign("^[0-9]?[A-Z]{1,2}[0-9]{1,3}[A-Z]{1,4}$", std::regex::extended);
		service.callsign = Upper(get("Callsign"));
		if (service.callsign.size() > 8 || !std::regex_match(service.callsign, callsign))
			errors.emplace_back("Callsign", "Callsign: " + service.callsign + " is no callsign");
	}
	for (const char m : Upper(get("Modules")))
	{
		if (' ' == m || ',' == m || std::string::npos != service.modules.find(m))
			continue;
		if (std::string::npos == modules.find(m))
			errors.emplace_back("Modules", std::string("Modules: ") + m + " is no configured module");
		service.modules += m;
	}
	if (has("Links"))
	{
		const char c = get("Links").empty() ? ' ' : get("Links")[0];
		service.links = 't' == c || 'T' == c || '1' == c;
	}
	const auto range = [&](const char *key, unsigned max, unsigned &value) {
		if (!has(key))
			return;
		value = Number(get(key), max);
		if (!value)
			errors.emplace_back(key, std::string(key) + ": a number from 1 to " + std::to_string(max));
	};
	range("Rate", 6000, service.rate);
	range("Calls", 26, service.calls);

	// which right needs what
	const bool to = service.text || service.voice, onModule = service.announce || service.listen;
	if (to && !has("Numbers"))
		errors.emplace_back("Allow", "text and voice need Numbers");
	else if (to && Split(get("Numbers")).empty())
		errors.emplace_back("Numbers", "Numbers: text and voice need one");
	if (onModule && Split(get("Modules")).empty())
		errors.emplace_back(has("Modules") ? "Modules" : "Allow", "announce and listen need Modules");
	if (service.announce && !has("Callsign"))
		errors.emplace_back("Allow", "announce needs Callsign");
	else if (service.listen && !has("Callsign") && !has("Name"))
		errors.emplace_back("Allow", "listen needs Callsign or Name, which the dashboard shows");
	if (errors.empty())
	{
		if (!to && has("Numbers"))
		{
			warnings.emplace_back("Numbers", "Numbers does nothing without text or voice");
			service.numbers.clear();
		}
		if (!to && has("Name") && !onModule)
		{
			warnings.emplace_back("Name", "Name does nothing without text, voice, announce or listen");
			service.name.clear();
		}
		if (!onModule && has("Modules"))
		{
			warnings.emplace_back("Modules", "Modules does nothing without announce or listen");
			service.modules.clear();
		}
		if (!onModule && has("Callsign"))
		{
			warnings.emplace_back("Callsign", "Callsign does nothing without announce or listen");
			service.callsign.clear();
		}
	}
	return errors.empty();
}

////////////////////////////////////////////////////////////////////////////////////////
// messages

CServiceInput::EState CServiceInput::Add(bool binary, const char *data, size_t len, bool last)
{
	if (m_Data.size() + len > (binary ? kServiceAudioLen : kServiceTextMax))
	{
		m_Data.clear();
		return EState::toolong;
	}
	m_Data.append(data, len);
	return last ? EState::whole : EState::more;
}

bool ParseServiceText(const std::string &text, nlohmann::json &message)
{
	message = nlohmann::json::parse(text, nullptr, false);
	if (!message.is_object())
		return false;
	const auto type = message.find("type");
	return type != message.end() && type->is_string();
}

bool ParseServiceAudio(const std::string &data, uint32_t &call, int16_t (&pcm)[kServiceSamples])
{
	if (data.size() != kServiceAudioLen)
		return false;
	const auto *d = reinterpret_cast<const uint8_t *>(data.data());
	call = uint32_t(d[0]) | uint32_t(d[1]) << 8 | uint32_t(d[2]) << 16 | uint32_t(d[3]) << 24;
	for (size_t i = 0; i < kServiceSamples; i++)
		pcm[i] = int16_t(uint16_t(d[4 + 2 * i] | d[5 + 2 * i] << 8));
	return true;
}

// a DMR ID, as a number or in digits, or a callsign or name; false when it is neither
static bool ParseStation(const nlohmann::json &message, const char *key, SStationId &id)
{
	const auto it = message.find(key);
	if (it == message.end())
		return false;
	id = SStationId();
	const std::string s = it->is_number_unsigned() ? std::to_string(it->get<uint64_t>()) : Upper(it->get<std::string>());
	if (std::string::npos == s.find_first_not_of("0123456789"))
		return 0 != (id.dmrid = Number(s, 0xffffff));
	// a callsign of more than 7 characters only with a suffix (CCallsign)
	if (s.size() > 9 || std::string::npos != s.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-/.") || (s.size() > 7 && std::string::npos == s.find_first_of("-/.")))
		return false;
	id.callsign = s;
	return true;
}

std::string ParseParties(const nlohmann::json &message, const SService &service, SServiceText &out)
{
	const auto &n = service.numbers;
	if (!ParseStation(message, "from", out.from) || (out.from.dmrid ? n.end() == std::find(n.begin(), n.end(), out.from.dmrid) : out.from.callsign != service.name))
		return "from: a number or the name of this service";
	if (!ParseStation(message, "to", out.to))
		return "to: a DMR ID or a callsign";
	return "";
}

std::string ParseSendText(const nlohmann::json &message, const SService &service, SServiceText &out)
{
	const std::string wrong = ParseParties(message, service, out);
	if (!wrong.empty())
		return wrong;
	out.text = message.value("text", "");
	return out.text.empty() ? "text: there is none" : "";
}

bool CServiceRate::Take(unsigned rate, std::chrono::steady_clock::time_point now)
{
	while (!m_Taken.empty() && now - m_Taken.front() >= std::chrono::minutes(1))
		m_Taken.pop_front();
	if (m_Taken.size() >= rate)
		return false;
	m_Taken.push_back(now);
	return true;
}

std::string ServiceText(const nlohmann::json &message)
{
	return message.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

std::string ServiceAudio(uint32_t call, const int16_t *pcm)
{
	std::string s;
	s.reserve(kServiceAudioLen);
	for (unsigned i = 0; i < 4; i++)
		s += char(call >> 8 * i & 0xff);
	for (size_t i = 0; i < kServiceSamples; i++)
	{
		s += char(uint16_t(pcm[i]) & 0xff);
		s += char(uint16_t(pcm[i]) >> 8);
	}
	return s;
}

nlohmann::json ServiceAnswer(const char *type, const nlohmann::json &ref)
{
	nlohmann::json m = { { "type", type } };
	if (!ref.is_null())
		m["ref"] = ref;
	return m;
}

nlohmann::json ServiceError(const nlohmann::json &ref, const std::string &reason)
{
	auto m = ServiceAnswer("error", ref);
	m["reason"] = reason;
	return m;
}
