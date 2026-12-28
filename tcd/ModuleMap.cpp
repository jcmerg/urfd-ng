// ModuleMap -- the reflectors of tcd.ini and the internal codes of their modules
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <algorithm>
#include <cctype>
#include <cstring>
#include <iostream>
#include <sstream>

#include "ModuleMap.h"
#include "ModuleIndex.h"

CModuleMap g_Modules;

constexpr size_t kMaxPerReflector = 26;

static bool validName(const std::string &name)
{
	if (name.empty() || name.size() > 8)
		return false;
	for (unsigned char c : name)
		if (!std::isalnum(c))
			return false;
	return true;
}

// the letters of s upper case; false on anything else or a letter twice
static bool letters(std::string &s, std::string &bad)
{
	for (size_t i = 0; i < s.size(); i++)
	{
		const unsigned char c = (unsigned char)s[i];
		if (!std::isalpha(c))
		{
			bad = std::string("'") + s[i] + "' is no module letter";
			return false;
		}
		s[i] = char(std::toupper(c));
		if (s.find(s[i]) != i)
		{
			bad = std::string("module ") + s[i] + " is given twice";
			return false;
		}
	}
	return true;
}

bool CModuleMap::ParseRefs(const std::vector<SReflectorConf> &refl, const std::string &text, std::vector<std::pair<size_t, char>> &refs, std::string &bad)
{
	refs.clear();
	std::istringstream words(text);
	std::string word;
	while (words >> word)
	{
		const auto slash = word.find('/');
		if (std::string::npos == slash)
		{
			if (refl.size() > 1)
			{
				bad = word;
				return false;
			}
			// one reflector: letters as today, anything else is skipped
			for (unsigned char c : word)
				if (std::isalpha(c))
					refs.emplace_back(0, char(std::toupper(c)));
			continue;
		}
		const std::string name(word.substr(0, slash)), letter(word.substr(slash + 1));
		size_t r = 0;
		while (r < refl.size() && (refl[r].name.empty() || refl[r].name != name))
			r++;
		if (r == refl.size() || letter.size() != 1 || !std::isalpha((unsigned char)letter[0]))
		{
			bad = word;
			return false;
		}
		refs.emplace_back(r, char(std::toupper((unsigned char)letter[0])));
	}
	return true;
}

bool CModuleMap::Build(const std::vector<SReflectorConf> &refl, const std::string &devicemods, std::string &error)
{
	m_refl.clear();
	m_codes.clear();
	m_devorder.clear();
	std::memset(m_reflOf, 255, sizeof(m_reflOf));
	std::memset(m_letterOf, 0, sizeof(m_letterOf));
	for (int i = 0; i < kMaxModules; i++)
		SetModuleSlot(char(0x80 + i), kModuleOther);

	if (refl.empty())
	{
		error = "no reflector: Reflector lines or ServerAddress, Port and Modules";
		return false;
	}
	std::vector<SReflectorConf> conf(refl);
	size_t total = 0, priv = 0;
	for (size_t r = 0; r < conf.size(); r++)
	{
		auto &c = conf[r];
		const std::string where = c.name.empty() ? std::string("Modules") : "Reflector " + c.name;
		if (refl.size() > 1 || !c.name.empty())
		{
			if (!validName(c.name))
			{
				error = "Reflector " + c.name + ": the name must be 1 to 8 letters and digits";
				return false;
			}
			for (size_t o = 0; o < r; o++)
				if (conf[o].name == c.name)
				{
					error = "Reflector " + c.name + ": the name " + c.name + " is used twice";
					return false;
				}
		}
		if (c.modules.size() + c.standby.size() > kMaxPerReflector)
		{
			error = where + ": at most 26 modules per reflector, " + std::to_string(c.modules.size() + c.standby.size()) + " given";
			return false;
		}
		std::string bad;
		if (!letters(c.modules, bad))
		{
			error = where + ": " + bad;
			return false;
		}
		if (!letters(c.standby, bad))
		{
			error = "StandbyModules: " + bad;
			return false;
		}
		if (c.modules.empty() && c.standby.empty())
		{
			error = where + ": no modules";
			return false;
		}
		for (char m : c.standby)
			if (std::string::npos != c.modules.find(m))
			{
				error = "StandbyModules: " + (c.name.empty() ? std::string(1, m) : c.name + "/" + m) + " is in its Reflector line as well";
				return false;
			}
		total += c.modules.size() + c.standby.size();
		priv += size_t(c.priv);
	}
	if (total > size_t(kMaxModules))
	{
		error = "at most 64 modules in all Reflector lines and StandbyModules, " + std::to_string(total) + " given";
		return false;
	}
	if (total + priv > size_t(kMaxModules))
	{
		error = "PrivateChannels: at most 64 modules and private channels together, " + std::to_string(total) + " and " + std::to_string(priv) + " given";
		return false;
	}

	m_refl = conf;
	const bool multi = m_refl.size() > 1;
	int i = 0;
	// slot: with one reflector; with several they go in turn
	auto add = [&](size_t r, char link, int slot) {
		const char code = multi ? char(0x80 + i) : link;
		SetModuleSlot(code, multi ? i : slot);
		m_reflOf[uint8_t(code)] = uint8_t(r);
		m_letterOf[uint8_t(code)] = link;
		m_codes[r] += code;
		i++;
	};
	for (size_t r = 0; r < m_refl.size(); r++)
	{
		m_codes.emplace_back();
		for (char m : m_refl[r].modules + m_refl[r].standby)
			add(r, m, m - 'A');
	}
	for (size_t r = 0; r < m_refl.size(); r++)
		for (int n = 0; n < m_refl[r].priv; n++)
			add(r, PrivateCode(n), 26 + n);

	// the modules that take the fixed AMBE channels first, in this order
	std::vector<std::pair<size_t, char>> refs;
	std::string bad;
	if (!ParseRefs(m_refl, devicemods, refs, bad))
	{
		error = "DeviceModules: '" + bad + "' is no module of a Reflector line (name/Letter)";
		return false;
	}
	for (const auto &ref : refs)
	{
		const char code = Code(ref.first, ref.second);
		if (0 == code)
		{
			if (multi)
			{
				error = "DeviceModules: " + m_refl[ref.first].name + "/" + ref.second + " is not in its Reflector line or StandbyModules";
				return false;
			}
			std::cerr << "Warning: module " << ref.second << " of DeviceModules is not in Modules or StandbyModules, ignored" << std::endl;
		}
		else if (std::string::npos == m_devorder.find(code))
			m_devorder += code;
	}
	return true;
}

char CModuleMap::Code(size_t r, char letter) const
{
	if (r >= m_codes.size())
		return 0;
	for (char code : m_codes[r])
		if (m_letterOf[uint8_t(code)] == letter)
			return code;
	return 0;
}

size_t CModuleMap::ReflectorOf(char code) const
{
	const uint8_t r = m_reflOf[uint8_t(code)];
	return r == 255 ? m_refl.size() : r;
}

char CModuleMap::LetterOf(char code) const
{
	return m_letterOf[uint8_t(code)];
}

char CModuleMap::CodeOfSlot(int slot) const
{
	if (Multi())
		return (slot >= 0 && slot < kMaxModules) ? char(0x80 + slot) : ' ';
	if (slot >= 26 && IsPrivate(PrivateCode(slot - 26)))
		return PrivateCode(slot - 26);
	return (slot >= 0 && slot < 26) ? char('A' + slot) : ' ';
}

std::string CModuleMap::Label(char code) const
{
	if (' ' == code || 0 == code)
		return std::string();
	if (!Multi())
		return ModuleLabel(code);
	const size_t r = ReflectorOf(code);
	if (r >= m_refl.size())
		return "?";
	return m_refl[r].name + "/" + ModuleLabel(m_letterOf[uint8_t(code)]);
}

std::string CModuleMap::Codes(size_t r) const
{
	return r < m_codes.size() ? m_codes[r] : std::string();
}

std::string CModuleMap::AllCodes() const
{
	std::string all, priv;
	for (const auto &codes : m_codes)
		for (char code : codes)
			(IsPrivate(code) ? priv : all) += code;
	return all + priv;
}

bool CModuleMap::ParseLabels(const std::string &text, std::string &codes) const
{
	codes.clear();
	std::vector<std::pair<size_t, char>> refs;
	std::string bad;
	if (!ParseRefs(m_refl, text, refs, bad))
		return false;
	for (const auto &ref : refs)
	{
		const char code = Code(ref.first, ref.second);
		if (0 == code || std::string::npos != codes.find(code))
			return false;
		codes += code;
	}
	return true;
}

std::string CModuleMap::Labels(const std::string &codes, char sep) const
{
	// one reflector: the letters as today, without a separator
	if (!Multi() && std::none_of(codes.begin(), codes.end(), [this](char code) { return IsPrivate(code); }))
		return codes;
	std::string text;
	for (char code : codes)
	{
		if (!text.empty())
			text += sep;
		text += Label(code);
	}
	return text;
}
