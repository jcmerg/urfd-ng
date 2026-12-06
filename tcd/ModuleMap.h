#pragma once

// ModuleMap -- the reflectors of tcd.ini and the internal codes of their modules
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later
//
// With one reflector (today's keys or one Reflector line) a module's code is its
// letter. With several, every (reflector, module) pair gets the code 0x80 + i, in
// the order of AllCodes(), and its slot i in ModuleIndex.h. Codes are bytes: they
// go through uint8_t, a char of 0x80 and up is negative.

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// one Reflector line (or today's ServerAddress/Port/Password/Modules, name "");
// modules and standby are letters
struct SReflectorConf { std::string name, address, password; uint16_t port; std::string modules, standby; };

class CModuleMap
{
public:
	// false and a message (naming the ini line or key) on any refusal of the spec
	bool Build(const std::vector<SReflectorConf> &refl, const std::string &devicemods, std::string &error);
	bool Multi() const { return m_refl.size() > 1; }
	size_t Reflectors() const { return m_refl.size(); }
	const SReflectorConf &Reflector(size_t r) const { return m_refl[r]; }
	char Code(size_t r, char letter) const;   // 0 if (r, letter) is not configured
	size_t ReflectorOf(char code) const;      // the reflector index of a code; Reflectors() for none
	char LetterOf(char code) const;           // 0 for none
	std::string Label(char code) const;       // "A" or "club/A"; "" for ' ' / 0
	char CodeOfSlot(int slot) const;          // the code of a ModuleSlot (ModuleIndex.h); ' ' for none
	std::string Codes(size_t r) const;        // the codes of reflector r: its modules, then its standby ones
	std::string AllCodes() const;             // all reflectors in line order, modules before standby per reflector
	std::string DeviceOrder() const { return m_devorder; } // DeviceModules as codes (empty: not given)
	bool ParseLabels(const std::string &text, std::string &codes) const; // "SF" (one reflector) or "main/S club/A"; false on unknown/duplicate
	std::string Labels(const std::string &codes, char sep) const;        // codes back to text; sep ' ' for ini/log, used by Save and JSON

	// the module references of text as (reflector, letter): with one reflector
	// letters (or name/Letter), with several name/Letter each; false with the
	// offending reference in bad. Whether the module is configured is not checked
	static bool ParseRefs(const std::vector<SReflectorConf> &refl, const std::string &text, std::vector<std::pair<size_t, char>> &refs, std::string &bad);

private:
	std::vector<SReflectorConf> m_refl;
	std::vector<std::string> m_codes;   // per reflector: its modules, then its standby ones
	std::string m_devorder;
	uint8_t m_reflOf[256];              // the reflector of a code, 255 for none
	char m_letterOf[256];               // the letter of a code, 0 for none
};

extern CModuleMap g_Modules;
