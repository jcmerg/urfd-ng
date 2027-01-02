/*
 *   Copyright (c) 2023 by Thomas A. Early N7TAE
 *
 *   This program is free software; you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation; either version 2 of the License, or
 *   (at your option) any later version.
 *
 *   This program is distributed in the hope that it will be useful,
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *   GNU General Public License for more details.
 *
 *   You should have received a copy of the GNU General Public License
 *   along with this program; if not, write to the Free Software
 *   Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */

#include <algorithm>
#include <iostream>
#include <fstream>
#include <vector>
#include <sstream>
#include <regex>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include "Configure.h"
#include "IniLine.h"
#include "G711.h"
#include "ModuleMap.h"
#include "ModuleIndex.h"

// ini file keywords
#define DMRGAININ      "DmrGainIn"
#define DMRGAINOUT     "DmrGainOut"
#define DSTARGAININ    "DStarGainIn"
#define DSTARGAINOUT   "DStarGainOut"
#define OUTGAIN_DSTAR  "OutputGainDStar"
#define OUTGAIN_DMR    "OutputGainDMR"
#define OUTGAIN_DMRBS  "OutputGainDMRBitstream"
#define OUTGAIN_YSF    "OutputGainYSF"
#define OUTGAIN_DSTARBS "OutputGainDStarBitstream"
#define OUTGAIN_USRP   "OutputGainUSRP"
#define OUTGAIN_IMBE   "OutputGainIMBE"
#define OUTGAIN_M17    "OutputGainM17"
#define TRANSCODE      "Transcode"
#define WORKERS        "Workers"
#define MODULES        "Modules"
#define STANDBYMODULES "StandbyModules"
#define SERVERADDRESS  "ServerAddress"
#define PASSWORD       "Password"
#define PORT           "Port"
#define DEVICESERIAL   "DeviceSerial"
#define DEVICECHANNELS "DeviceChannels"
#define DEVICESTICKY "DeviceSticky"
#define DEVICEMODULES  "DeviceModules"
#define DEVICECOMPAND  "DeviceCompand"
#define AGCENABLE      "AGC"
#define AGCTARGET      "AGCTarget"
#define AGCATTACK      "AGCAttack"
#define AGCRELEASE     "AGCRelease"
#define AGCMAXGAINDOWN "AGCMaxGainDown"
#define AGCDIGITALGATE  "AGCDigitalNoiseGate"
#define AGCDIGITALUP    "AGCDigitalMaxGainUp"
#define AGCDIGITALFLOOR "AGCDigitalGateFloor"
#define AGCANALOGGATE  "AGCAnalogNoiseGate"
#define AGCANALOGUP    "AGCAnalogMaxGainUp"
#define AGCANALOGFLOOR "AGCAnalogGateFloor"
#define AGCANALOGNS    "AGCAnalogNoiseSuppress"
#define AGCANALOGNF    "AGCAnalogNoiseFilter"
#define MONITORENABLE  "Monitor"
#define MONITORBIND    "MonitorBindAddress"
#define MONITORHTTP    "MonitorHttpPort"
#define MONITORSTATS   "MonitorStatsPort"
#define MONITORVIEW    "MonitorView"
#define MONITORPASS    "MonitorPassword"
#define MONITORUSER    "MonitorUser"
#define STREAMLOG      "StreamLog"
#define STATSLOG       "StatsLog"
#define STATSLOGDIR    "StatsLogDir"
#define STATSLOGRETAIN "StatsLogRetain"
#define CODECPLUGIN    "CodecPlugin"
#define REFLECTOR      "Reflector"
#define PRIVATECHANNELS "PrivateChannels"
#define PRIVATESTANDBY "PrivateStandby"
#define PRIVATEDEVICES "PrivateDevices"

static inline void split(const std::string &s, char delim, std::vector<std::string> &v)
{
	std::istringstream iss(s);
	std::string item;
	while (std::getline(iss, item, delim))
		v.push_back(item);
}

// trim from start (in place)
static inline void ltrim(std::string &s) {
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), [](int ch) {
        return !std::isspace(ch);
    }));
}

// trim from end (in place)
static inline void rtrim(std::string &s) {
    s.erase(std::find_if(s.rbegin(), s.rend(), [](int ch) {
        return !std::isspace(ch);
    }).base(), s.end());
}

// trim from both ends (in place)
static inline void trim(std::string &s) {
    ltrim(s);
    rtrim(s);
}

static std::string lower(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
	return s;
}

// PrivateChannels = 8, or with several reflectors main/8 club/4, into refl; without
// the key 8 with one reflector and none with several. false with what is wrong in bad
static bool PrivateChannels(const std::string &text, std::vector<SReflectorConf> &refl, std::string &bad)
{
	if (text.empty() && refl.size() == 1)
		refl[0].priv = 8;	// always fits: at most 26 modules
	std::istringstream words(text);
	std::string word;
	std::vector<bool> given(refl.size());
	while (words >> word)
	{
		const auto slash = word.find('/');
		const std::string number(std::string::npos == slash ? word : word.substr(slash + 1));
		size_t r = 0;
		if (std::string::npos == slash)
		{
			if (refl.size() > 1)
			{
				bad = "'" + word + "': <name>/<number> for each reflector expected";
				return false;
			}
		}
		else
			while (r < refl.size() && (refl[r].name.empty() || refl[r].name != word.substr(0, slash)))
				r++;
		if (r == refl.size() || given[r])
		{
			bad = "'" + word + "' " + (r == refl.size() ? "names no Reflector line" : "is one too many for its reflector");
			return false;
		}
		if (number.empty() || number.size() > 2 || number.find_first_not_of("0123456789") != std::string::npos || std::stoi(number) > kMaxPrivate)
		{
			bad = "'" + word + "': 0 to 26 private channels per reflector";
			return false;
		}
		given[r] = true;
		refl[r].priv = std::stoi(number);
	}
	return true;
}

bool CConfigure::ReadData(const std::string &path)
// returns true on failure
{
	ini_path = path;
	std::regex IPv4RegEx = std::regex("^((25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9][0-9]|[0-9])\\.){3,3}(25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9][0-9]|[0-9]){1,1}$", std::regex::extended);
	std::regex IPv6RegEx = std::regex("^(([0-9a-fA-F]{1,4}:){7,7}[0-9a-fA-F]{1,4}|([0-9a-fA-F]{1,4}:){1,7}:|([0-9a-fA-F]{1,4}:){1,6}(:[0-9a-fA-F]{1,4}){1,1}|([0-9a-fA-F]{1,4}:){1,5}(:[0-9a-fA-F]{1,4}){1,2}|([0-9a-fA-F]{1,4}:){1,4}(:[0-9a-fA-F]{1,4}){1,3}|([0-9a-fA-F]{1,4}:){1,3}(:[0-9a-fA-F]{1,4}){1,4}|([0-9a-fA-F]{1,4}:){1,2}(:[0-9a-fA-F]{1,4}){1,5}|([0-9a-fA-F]{1,4}:){1,1}(:[0-9a-fA-F]{1,4}){1,6}|:((:[0-9a-fA-F]{1,4}){1,7}|:))$", std::regex::extended);
	// a host name is resolved by getaddrinfo() on every connect, so a changed DNS entry is picked up on reconnect
	std::regex HostRegEx = std::regex("^([a-zA-Z0-9]([a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?\\.)*[a-zA-Z0-9]([a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?\\.?$", std::regex::extended);

	std::string modstmp, standbytmp, devmodstmp, porttmp, privtmp, privstandby("auto");
	// the Reflector lines, and whether one of today's keys for the one reflector was given
	std::vector<std::string> refllines;
	bool legacy = false;

	std::ifstream cfgfile(path.c_str(), std::ifstream::in);
	if (! cfgfile.is_open()) {
		std::cerr << "ERROR: '" << path << "' was not found!" << std::endl;
		return true;
	}

	std::string line;
	unsigned counter = 0;
	while (std::getline(cfgfile, line))
	{
		if (1 == ++counter)
			DropBom(line);
		trim(line);
		if (3 > line.size())
			continue;	// can't be anything
		if ('#' == line.at(0))
			continue;	// skip comments

		// at the first '=': a password may have more
		const auto eqpos = line.find('=');
		if (std::string::npos == eqpos)
		{
			// not the line itself: it may be a password
			std::cout << "WARNING: line #" << counter << " does not contain an equal sign, skipping" << std::endl;
			continue;
		}
		std::string key(line.substr(0, eqpos));
		rtrim(key);
		// as urfd reads its [Transcoder] Password
		bool hash = false;
		const std::string value(IniValueOf(line.substr(eqpos + 1), &hash));
		if (hash)
			std::cout << "NOTE: line #" << counter << ": the '#' belongs to the value of " << key << ", a comment needs a space before or after it" << std::endl;
		// for the fixed words (on, off, auto, pool ...): On and AUTO are as good
		const std::string word(lower(value));
		if (key.empty() || value.empty())
		{
			std::cout << "WARNING: line #" << counter << ": missing key or value" << std::endl;
			continue;
		}
		if (0 == key.compare(SERVERADDRESS))
		{
			address.assign(value);
			legacy = true;
		}
		else if (0 == key.compare(PASSWORD))
		{
			password.assign(value);
			legacy = true;
		}
		else if (0 == key.compare(PORT))
		{
			porttmp.assign(value);
			legacy = true;
		}
		else if (0 == key.compare(MODULES))
		{
			modstmp.assign(value);
			legacy = true;
		}
		else if (0 == key.compare(REFLECTOR))
			refllines.push_back(value);
		else if (0 == key.compare(STANDBYMODULES))
			standbytmp.assign(value);
		else if (0 == key.compare(PRIVATECHANNELS))
			privtmp.assign(value);
		else if (0 == key.compare(PRIVATESTANDBY))
		{
			if (word == "auto" || word == "on" || word == "off") privstandby = word;
			else std::cerr << "Warning: unknown " << PRIVATESTANDBY << " '" << value << "' (auto, on or off), using '" << privstandby << "'" << std::endl;
		}
		else if (0 == key.compare(PRIVATEDEVICES))
		{
			if (word == "on")       private_devices = true;
			else if (word == "off") private_devices = false;
			else std::cerr << "Warning: unknown " << PRIVATEDEVICES << " '" << value << "' (on or off), using '" << (private_devices ? "on" : "off") << "'" << std::endl;
		}
		else if (0 == key.compare(DSTARGAININ))
			dstar_in = getSigned(key, value, dstar_in);
		else if (0 == key.compare(DSTARGAINOUT))
			dstar_out = getSigned(key, value, dstar_out);
		else if (0 == key.compare(DMRGAININ))
			dmr_in = getSigned(key, value, dmr_in);
		else if (0 == key.compare(DMRGAINOUT))
			dmr_out = getSigned(key, value, dmr_out);
		else if (0 == key.compare(OUTGAIN_DSTAR))
			outgain_dstar = getSigned(key, value, outgain_dstar);
		else if (0 == key.compare(OUTGAIN_DMR))
		{
			outgain_dmr = getSigned(key, value, outgain_dmr);
			if (outgain_dmr > 0) std::cerr << "Warning: " << OUTGAIN_DMR << " > 0 is unusual (amplifies all DMR/YSF output)" << std::endl;
		}
		else if (0 == key.compare(OUTGAIN_DMRBS))
			outgain_dmr_bitstream = std::clamp(getSigned(key, value, outgain_dmr_bitstream), -24, 0);
		else if (0 == key.compare(OUTGAIN_YSF))
		{
			outgain_ysf = std::clamp(getSigned(key, value, outgain_ysf), -36, 24);
			outgain_ysf_set = true;
		}
		else if (0 == key.compare(OUTGAIN_DSTARBS))
			outgain_dstar_bitstream = std::clamp(getSigned(key, value, outgain_dstar_bitstream), -24, 0);
		else if (0 == key.compare(OUTGAIN_USRP))
			outgain_usrp = getSigned(key, value, outgain_usrp);
		else if (0 == key.compare(OUTGAIN_IMBE))
			outgain_imbe = getSigned(key, value, outgain_imbe);
		else if (0 == key.compare(OUTGAIN_M17))
			outgain_m17 = getSigned(key, value, outgain_m17);
		else if (0 == key.compare(TRANSCODE))
		{
			if (word == "direct")     transcode_direct = true;
			else if (word == "audio") transcode_direct = false;
			else { std::cerr << "Warning: unknown " << TRANSCODE << " '" << value << "', using 'direct'" << std::endl; transcode_direct = true; }
		}
		else if (0 == key.compare(WORKERS))
		{
			// a bad value keeps 0: auto
			workers = word == "auto" ? 0 : int(getUnsigned(key, value, 1, kMaxModules, 0));
		}
		else if (const int k = SameModeOf(key); k >= 0)
		{
			if (word == "off")                     same_mode[k] = false;
			else if (word == "on")                same_mode[k] = true;
			else
			{
				std::cerr << "Warning: unknown " << key << " '" << value << "' (on or off), using 'on'" << std::endl;
				same_mode[k] = true;
			}
		}
		else if (0 == key.compare(DEVICESERIAL))
		{
			// the serial, then the options of the device
			std::istringstream words(value);
			std::string serial, option;
			words >> serial;
			if (lower(serial) == "none")
			{
				no_devices = true;
				continue;
			}
			device_serials.push_back(serial);
			while (words >> option)
			{
				if (lower(option) == "mixed")
					mixed_serials.push_back(serial);
				else
					std::cerr << "Warning: unknown option '" << option << "' of " << DEVICESERIAL << " " << serial << std::endl;
			}
		}
		else if (0 == key.compare(DEVICECOMPAND))
		{
			if (word == "linear")    device_compand = COMPAND_LINEAR;
			else if (word == "ulaw") device_compand = COMPAND_ULAW;
			else if (word == "alaw") device_compand = COMPAND_ALAW;
			else std::cerr << "Warning: unknown " << DEVICECOMPAND << " '" << value << "', using 'linear'" << std::endl;
		}
		else if (0 == key.compare(DEVICECHANNELS))
		{
			if (word == "pool")         device_channels = 1;
			else if (word == "balance") device_channels = 2;
			else if (word == "fixed")   device_channels = 0;
			else std::cerr << "Warning: unknown " << DEVICECHANNELS << " '" << value << "', using 'fixed'" << std::endl;
		}
		else if (0 == key.compare(DEVICESTICKY))
		{
			const int s = std::atoi(value.c_str());
			if (value.empty() || s < 0 || s > 300 || value.find_first_not_of("0123456789") != std::string::npos)
				std::cerr << "Warning: " << DEVICESTICKY << " '" << value << "' is not 0 to 300 seconds, using 10" << std::endl;
			else
				device_sticky = s;
		}
		else if (0 == key.compare(DEVICEMODULES))
			devmodstmp.assign(value);
		else if (0 == key.compare(AGCENABLE))
			agc_enabled = getBool(key, value);
		else if (0 == key.compare(AGCTARGET))
			agc_target = getFloat(key, value, AgcRange::target, agc_target);
		else if (0 == key.compare(AGCATTACK))
			agc_attack = getFloat(key, value, AgcRange::attack, agc_attack);
		else if (0 == key.compare(AGCRELEASE))
			agc_release = getFloat(key, value, AgcRange::release, agc_release);
		else if (0 == key.compare(AGCMAXGAINDOWN))
			agc_maxgain_down = getFloat(key, value, AgcRange::maxgain, agc_maxgain_down);
		else if (0 == key.compare(AGCDIGITALGATE))
			agc_digital_noisegate = getFloat(key, value, AgcRange::gate, agc_digital_noisegate);
		else if (0 == key.compare(AGCDIGITALUP))
			agc_digital_maxgain_up = getFloat(key, value, AgcRange::maxgain, agc_digital_maxgain_up);
		else if (0 == key.compare(AGCDIGITALFLOOR))
			agc_digital_gatefloor = getFloat(key, value, AgcRange::floor, agc_digital_gatefloor);
		else if (0 == key.compare(AGCANALOGGATE))
			agc_analog_noisegate = getFloat(key, value, AgcRange::gate, agc_analog_noisegate);
		else if (0 == key.compare(AGCANALOGUP))
			agc_analog_maxgain_up = getFloat(key, value, AgcRange::maxgain, agc_analog_maxgain_up);
		else if (0 == key.compare(AGCANALOGFLOOR))
			agc_analog_gatefloor = getFloat(key, value, AgcRange::floor, agc_analog_gatefloor);
		else if (0 == key.compare(AGCANALOGNS))
			agc_analog_noisesuppress = getFloat(key, value, AgcRange::noisesuppress, agc_analog_noisesuppress);
		else if (0 == key.compare(AGCANALOGNF))
		{
			const int filter = NoiseFilterOf(word);
			if (filter < 0)
				std::cerr << "Warning: unknown " << AGCANALOGNF << " '" << value << "', using 'speex'" << std::endl;
			agc_analog_noisefilter = filter < 0 ? int(kFilterSpeex) : filter;
		}
		else if (0 == key.compare(MONITORENABLE))
			monitor_enabled = getBool(key, value);
		else if (0 == key.compare(MONITORBIND))
			monitor_bind = value;
		else if (0 == key.compare(MONITORHTTP))
			monitor_http_port = (uint16_t)getUnsigned(key, value, 1, 65535, monitor_http_port);
		else if (0 == key.compare(MONITORPASS))
			monitor_password = value;
		else if (0 == key.compare(MONITORUSER))
		{
			if (value.find(':') != std::string::npos)
				std::cerr << "ERROR: MonitorUser '" << value << "' has a ':', which tcdmon puts between user and password: MonitorUser is not set" << std::endl;
			else
				monitor_user = value;
		}
		else if (0 == key.compare(MONITORVIEW))
		{
			if (word == "cards") monitor_view = 1;
			else if (word == "compact") monitor_view = 2;
			else if (word == "auto") monitor_view = 0;
			else std::cerr << "Warning: unknown " << MONITORVIEW << " '" << value << "', using 'auto'" << std::endl;
		}
		else if (0 == key.compare(MONITORSTATS))
			monitor_stats_port = (uint16_t)getUnsigned(key, value, 1, 65535, monitor_stats_port);
		else if (0 == key.compare(STREAMLOG))
			streamlog = getBool(key, value);
		else if (0 == key.compare(STATSLOG))
			statslog_enabled = getBool(key, value);
		else if (0 == key.compare(STATSLOGDIR))
			statslog_dir = value;
		else if (0 == key.compare(STATSLOGRETAIN))
			statslog_retain = (int)getUnsigned(key, value, 1, 8760, statslog_retain);
		else if (0 == key.compare(CODECPLUGIN))
			codec_plugins.push_back(word == "op25" || word == "codec2" ? word : value);
		else if (const int k = ChoiceOfIni(key); k >= 0)
			codec_choice[k] = word == "dvsi" || word == "op25" || word == "codec2" ? word : value;
		else
			unknown_lines.emplace_back(key, value);	// perhaps a codec plugin's, see CodecPlugins.cpp
	}
	cfgfile.close();

	auto isAddress = [&](const std::string &a) {
		return std::regex_match(a, IPv4RegEx) || std::regex_match(a, IPv6RegEx) || (a.size() <= 253 && std::regex_match(a, HostRegEx));
	};
	// P1 is a private channel: with one reflector it would be read as module P
	const std::regex privateName("(^|[ \t/])[Pp][0-9]+([ \t]|$)");
	for (const auto &[key, value] : { std::make_pair(STANDBYMODULES, &standbytmp), std::make_pair(DEVICEMODULES, &devmodstmp) })
		if (std::regex_search(*value, privateName))
		{
			std::cerr << "ERROR: " << key << " = " << *value << ": a private channel is no module. Halt." << std::endl;
			return true;
		}
	std::vector<SReflectorConf> refl;
	std::string error;
	if (! refllines.empty())
	{
		if (legacy)
		{
			std::cerr << "ERROR: " << REFLECTOR << " lines and " << SERVERADDRESS << "/" << PORT << "/" << PASSWORD << "/" << MODULES << " given: use the one or the other. Halt." << std::endl;
			return true;
		}
		// Reflector = <name> <address> <port> <password or -> <modules>
		for (const auto &value : refllines)
		{
			std::istringstream words(value);
			std::vector<std::string> f;
			std::string w;
			while (words >> w)
				f.push_back(w);
			if (f.size() != 5)
			{
				std::cerr << "ERROR: " << REFLECTOR << " = " << value << ": <name> <address> <port> <password or -> <modules> expected. Halt." << std::endl;
				return true;
			}
			if (! isAddress(f[1]))
			{
				std::cerr << "ERROR: " << REFLECTOR << " = " << value << ": '" << f[1] << "' is neither an IP address nor a host name. Halt." << std::endl;
				return true;
			}
			const unsigned long p = (f[2].find_first_not_of("0123456789") == std::string::npos) ? std::strtoul(f[2].c_str(), nullptr, 10) : 0;
			if (p < 1025 || p > 49000)
			{
				std::cerr << "ERROR: " << REFLECTOR << " = " << value << ": port '" << f[2] << "' must be between 1025 and 49000. Halt." << std::endl;
				return true;
			}
			refl.push_back({ f[0], f[1], f[3] == "-" ? std::string() : f[3], uint16_t(p), f[4], std::string() });
		}
		// StandbyModules: letters with one reflector, name/Letter with several
		std::vector<std::pair<size_t, char>> refs;
		std::string bad;
		if (! CModuleMap::ParseRefs(refl, standbytmp, refs, bad))
		{
			std::cerr << "ERROR: " << STANDBYMODULES << ": '" << bad << "' is no module of a Reflector line (name/Letter). Halt." << std::endl;
			return true;
		}
		for (const auto &ref : refs)
			if (std::string::npos == refl[ref.first].standby.find(ref.second))
				refl[ref.first].standby += ref.second;
	}
	else
	{
		for (auto c : modstmp)
		{
			if (isalpha(c))
			{
				if (islower(c))
					c = toupper(c);
				if (std::string::npos == tcmods.find(c))
					tcmods.append(1, c);
			}
		}
		// standby modules come after the others: the devices take the first modules
		for (auto c : standbytmp)
		{
			if (isalpha(c))
			{
				c = toupper(c);
				if (std::string::npos != tcmods.find(c) && std::string::npos == standbymods.find(c))
				{
					std::cerr << "ERROR: module " << c << " is in " << MODULES << " and " << STANDBYMODULES << ". Halt." << std::endl;
					return true;
				}
				if (std::string::npos == standbymods.find(c))
					standbymods.append(1, c);
			}
		}
		if (tcmods.empty() && standbymods.empty())
		{
			std::cerr << "ERROR: no identifable module letters in '" << modstmp << "'. Halt." << std::endl;
			return true;
		}

		if (! isAddress(address))
		{
			std::cerr << "ERROR: '" << address << "' is neither an IP address nor a host name, Halt." << std::endl;
			return true;
		}

		port = std::strtoul(porttmp.c_str(), nullptr, 10);
		if (port < 1025 || port > 49000)
		{
			std::cerr << "ERROR: Port '" << porttmp << "' must be between 1025 and 49000. Halt." << std::endl;
			return true;
		}
		refl.push_back({ std::string(), address, password, port, tcmods, standbymods });
	}

	if (! PrivateChannels(privtmp, refl, error))
	{
		std::cerr << "ERROR: " << PRIVATECHANNELS << " = " << privtmp << ": " << error << ". Halt." << std::endl;
		return true;
	}
	for (auto &c : refl)
		c.privStandby = privstandby == "on" || (privstandby == "auto" && ! c.standby.empty());

	// the module codes; DeviceModules: the modules that take the fixed AMBE channels first, in this order
	if (! g_Modules.Build(refl, devmodstmp, error))
	{
		std::cerr << "ERROR: " << error << ". Halt." << std::endl;
		return true;
	}
	// Modules and then StandbyModules, of all reflectors in line order
	tcmods.clear();
	standbymods.clear();
	std::string priv;
	for (size_t r = 0; r < g_Modules.Reflectors(); r++)
	{
		const std::string codes(g_Modules.Codes(r));
		const size_t n = g_Modules.Reflector(r).modules.size();
		const size_t s = g_Modules.Reflector(r).standby.size();
		tcmods += codes.substr(0, n);
		standbymods += codes.substr(n, s);
		priv += codes.substr(n + s);
	}
	tcmods += standbymods;
	allmods = tcmods + priv;
	devicemods = g_Modules.DeviceOrder();
	// the legacy path (one reflector) connects to the first
	address = g_Modules.Reflector(0).address;
	password = g_Modules.Reflector(0).password;
	port = g_Modules.Reflector(0).port;

	if (refllines.empty())
	{
		std::cout << MODULES << " = " << tcmods.substr(0, tcmods.size() - standbymods.size()) << std::endl;
		if (! standbymods.empty())
			std::cout << STANDBYMODULES << " = " << standbymods << " (taken while no other transcoder has them)" << std::endl;
		std::cout << SERVERADDRESS << " = " << address << std::endl;
		std::cout << PASSWORD << " = " << (password.empty() ? "(none)" : "(set)") << std::endl;
		std::cout << PORT << " = " << port << std::endl;
	}
	else
	{
		for (size_t r = 0; r < g_Modules.Reflectors(); r++)
		{
			const auto &c = g_Modules.Reflector(r);
			std::cout << REFLECTOR << " = " << c.name << " " << c.address << " port " << c.port << ", password " << (c.password.empty() ? "(none)" : "(set)") << ", modules " << c.modules << std::endl;
		}
		if (! standbymods.empty())
			std::cout << STANDBYMODULES << " = " << g_Modules.Labels(standbymods, ' ') << " (taken while no other transcoder has them)" << std::endl;
	}
	if (! priv.empty())
	{
		std::cout << PRIVATECHANNELS << " =";
		for (size_t r = 0; r < g_Modules.Reflectors(); r++)
		{
			const auto &c = g_Modules.Reflector(r);
			if (c.priv)
				std::cout << " " << (g_Modules.Multi() ? c.name + "/" : std::string()) << c.priv << (c.privStandby ? " (standby)" : "");
		}
		std::cout << ", " << PRIVATEDEVICES << " = " << (private_devices ? "on" : "off") << std::endl;
	}
	if (device_channels == 1)
		std::cout << DEVICECHANNELS << " = pool (a stream takes a free AMBE channel, whatever its module)" << std::endl;
	if (device_channels == 2)
		std::cout << DEVICECHANNELS << " = balance (new streams go round the AMBE pairs and codec plugins, " << DEVICESTICKY << " = " << device_sticky << " s)" << std::endl;
	if (! devicemods.empty())
		std::cout << DEVICEMODULES << " = " << g_Modules.Labels(devicemods, ' ') << " (the fixed AMBE channels go to these modules first)" << std::endl;
	if (device_compand != COMPAND_LINEAR)
		std::cout << DEVICECOMPAND << " = " << CompandName(device_compand) << " (speech to and from the AMBE devices in 8 bits)" << std::endl;
	std::cout << DSTARGAININ << " = " << dstar_in << std::endl;
	std::cout << DSTARGAINOUT << " = " << dstar_out << std::endl;
	std::cout << DMRGAININ << " = " << dmr_in << std::endl;
	std::cout << DMRGAINOUT << " = " << dmr_out << std::endl;
	const int bs_dstar = BitstreamPart(outgain_dstar, outgain_dstar_bitstream), bs_dmr = BitstreamPart(outgain_dmr, outgain_dmr_bitstream);
	if (outgain_dstar != 0) std::cout << OUTGAIN_DSTAR << " = " << outgain_dstar << (bs_dstar ? " (non-D-Star sources: " + std::to_string(bs_dstar) + " dB of it through b2 after the encoder)" : std::string()) << std::endl;
	if (outgain_dmr != 0)   std::cout << OUTGAIN_DMR << " = " << outgain_dmr << (bs_dmr ? " (non-DMR sources: " + std::to_string(bs_dmr) + " dB of it through b2 after the encoder)" : std::string()) << std::endl;
	if (outgain_ysf_set && outgain_ysf != outgain_dmr)
	{
		const int diff = std::clamp(outgain_ysf - outgain_dmr, -24, 12);
		std::cout << OUTGAIN_YSF << " = " << outgain_ysf << " (YSF DN; the reflector sets the " << diff << " dB to " << OUTGAIN_DMR << " in the frames it sends to YSF)" << std::endl;
		if (diff != outgain_ysf - outgain_dmr)
			std::cerr << "Warning: " << OUTGAIN_YSF << " is " << (outgain_ysf - outgain_dmr) << " dB from " << OUTGAIN_DMR << ", the reflector moves YSF DN by -24 to +12 dB: " << (outgain_dmr + diff) << " in effect" << std::endl;
	}
	if (outgain_usrp != 0)  std::cout << OUTGAIN_USRP << " = " << outgain_usrp << std::endl;
	if (outgain_imbe != 0)  std::cout << OUTGAIN_IMBE << " = " << outgain_imbe << std::endl;
	if (outgain_m17 != 0)   std::cout << OUTGAIN_M17 << " = " << outgain_m17 << std::endl;
	static const char *const sameWhat[kSameModes] = {
		"DMR -> DMR/YSF: AGC gain + DmrGainOut/In + OutputGainDMR through b2 in the AMBE2+ frame",
		"D-Star -> D-Star: AGC gain + DStarGainOut/In + OutputGainDStar through b2 in the D-Star frame",
		"P25 -> P25: AGC gain + OutputGainIMBE through b2 in the IMBE frame",
		"M17 -> M17: AGC gain + OutputGainM17 through the Codec2 energy",
		"USRP/SVX -> USRP/SVX: the audio after noise suppression, AGC and OutputGainUSRP" };
	for (int k = 0; k < kSameModes; k++)
		std::cout << SameModeKey(k) << " = " << (same_mode[k] ? std::string("on (") + sameWhat[k] + ")" : std::string("off")) << std::endl;
	std::cout << WORKERS << " = " << (workers ? std::to_string(workers) : std::string("auto")) << std::endl;
	std::cout << TRANSCODE << " = " << (transcode_direct ? "direct (a codec plugin codes D-Star, DMR/YSF and P25 from each other's frames where it can)" : "audio (every codec is encoded from the decoded audio)") << std::endl;
	if (agc_enabled)
	{
		std::cout << "AGC = enabled, Target=" << agc_target << "dBFS, Attack=" << agc_attack << "ms, Release=" << agc_release << "ms, Down=-" << agc_maxgain_down << "dB" << std::endl;
		std::cout << "AGC digital: Up=+" << agc_digital_maxgain_up << "dB, Gate=" << agc_digital_noisegate << "dBFS, GateFloor=" << agc_digital_gatefloor << "dB" << std::endl;
		std::cout << "AGC analog (SVX/USRP): Up=+" << agc_analog_maxgain_up << "dB, Gate=" << agc_analog_noisegate << "dBFS, GateFloor=" << agc_analog_gatefloor << "dB, NoiseFilter=" << NoiseFilterName(agc_analog_noisefilter) << ", NoiseSuppress=" << agc_analog_noisesuppress << "dB" << std::endl;
	}
	else
		std::cout << "AGC = disabled" << std::endl;
	if (monitor_enabled)
	{
		std::cout << "Monitor = " << monitor_bind << ", HTTP:" << monitor_http_port << " Stats:" << monitor_stats_port << ", password " << (monitor_password.empty() ? "none" : "set") << (monitor_user.empty() ? "" : ", user " + monitor_user) << std::endl;
		if (monitor_password.empty() && 0 != monitor_bind.compare(0, 4, "127."))
			std::cout << "WARNING: the monitor listens on " << monitor_bind << " without a MonitorPassword: anyone who reaches it can change the levels and save them" << std::endl;
	}

	return false;
}

int CConfigure::getSigned(const std::string &key, const std::string &value, int def) const
{
	char *end = nullptr;
	errno = 0;
	const long l = strtol(value.c_str(), &end, 10);
	if (*end || errno)
	{
		std::cout << "WARNING: " << key << " = " << value << " is no number. Keep " << def << "!" << std::endl;
		return def;
	}
	int i = int(std::clamp(l, -1000L, 1000L));
	if (i < -40)
	{
		std::cout << "WARNING: " << key << " = " << value << " is too low. Limit to -40!" << std::endl;
		i = -40;
	}
	else if (i > 40)
	{
		std::cout << "WARNING: " << key << " = " << value << " is too high. Limit to 40!" << std::endl;
		i = 40;
	}
	return i;
}

bool CConfigure::getBool(const std::string &key, const std::string &value) const
{
	bool known;
	const bool on = IniBool(value, &known);
	if (!known)
		std::cout << "WARNING: " << key << " = " << value << " is neither true nor false, taken as false" << std::endl;
	return on;
}

unsigned CConfigure::getUnsigned(const std::string &key, const std::string &value, unsigned lo, unsigned hi, unsigned def) const
{
	char *end = nullptr;
	errno = 0;
	const unsigned long l = strtoul(value.c_str(), &end, 10);
	if (!isdigit((unsigned char)value[0]) || *end || errno)
	{
		std::cout << "WARNING: " << key << " = " << value << " is no number. Keep " << def << "!" << std::endl;
		return def;
	}
	if (l < lo || l > hi)
	{
		std::cout << "WARNING: " << key << " = " << value << " is out of range (" << lo << " to " << hi << "). Keep " << def << "!" << std::endl;
		return def;
	}
	return unsigned(l);
}

float CConfigure::getFloat(const std::string &key, const std::string &value, SRange range, float def) const
{
	char *end = nullptr;
	const float f = strtof(value.c_str(), &end);
	if (*end || !std::isfinite(f))
	{
		std::cout << "WARNING: " << key << " = " << value << " is no number. Keep " << def << "!" << std::endl;
		return def;
	}
	if (f < range.lo || f > range.hi)
	{
		const float c = std::clamp(f, range.lo, range.hi);
		std::cout << "WARNING: " << key << " = " << value << " is out of range (" << range.lo << " to " << range.hi << "). Limit to " << c << "!" << std::endl;
		return c;
	}
	return f;
}


int CConfigure::GetGain(EGainType gt) const
{
	switch (gt)
	{
		case EGainType::dmrin:    return dmr_in;
		case EGainType::dmrout:   return dmr_out;
		case EGainType::dstarin:  return dstar_in;
		case EGainType::dstarout: return dstar_out;
		case EGainType::outgain_dstar: return outgain_dstar;
		case EGainType::outgain_dmr:   return outgain_dmr;
		case EGainType::outgain_usrp:  return outgain_usrp;
		case EGainType::outgain_imbe:  return outgain_imbe;
		case EGainType::outgain_m17:   return outgain_m17;
		default:                       return 0;
	}
}
