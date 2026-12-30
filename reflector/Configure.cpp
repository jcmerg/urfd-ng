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

#include <sstream>
#include <arpa/inet.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <unistd.h>
#include <iostream>
#include <iomanip>
#include <fstream>
#include <cstring>
#include <strings.h>
#include <vector>
#include <list>
#include <map>
#include <set>
#include <tuple>
#include <algorithm>
#include <regex>
#include <stdexcept>
#include <cctype>
#include <cerrno>
#include <cmath>

#include "IniLine.h"
#include "ListFile.h"
#include "Global.h"
#include "CurlGet.h"
#include "ExternalIp.h"
#include "MmdvmClientConfig.h"
#include "ProtocolNames.h"
#include "AprsStations.h"
#include "PrivateIds.h"
#include "AccessRules.h"

// ini file keywords
#define JAUTOLINKMODULE          "AutoLinkModule"
#define JBINDINGADDRESS          "BindingAddress"
#define JBLACKLISTPATH           "BlacklistPath"
#define JBOOTSTRAP               "Bootstrap"
#define JXLXPEER                 "XLXPeer"
#define JBRANDMEISTER            "Brandmeister"  // legacy
#define JCALLSIGN                "Callsign"
#define JCOUNTRY                 "Country"
#define JDASHBOARDURL            "DashboardUrl"
#define JDCS                     "DCS"
#define JDEFAULTID               "DefaultId"
#define JDEFAULTRXFREQ           "DefaultRxFreq"
#define JDEFAULTTXFREQ           "DefaultTxFreq"
#define JDESCRIPTION             "Description"
#define JDEXTRA                  "DExtra"
#define JDMRIDDB                 "DMR ID DB"
#define JDMRPLUS                 "DMRPlus"
#define JDPLUS                   "DPlus"
#define JENABLE                  "Enable"
#define JFILES                   "Files"
#define JFILEPATH                "FilePath"
#define JG3                      "G3"
#define JG3TERMINALPATH          "G3TerminalPath"
#define JINTERLINKPATH           "InterlinkPath"
#define JIPADDRESS               "IPAddress"
#define JIPADDRESSES             "IP Addresses"
#define JIPV4BINDING             "IPv4Binding"
#define JIPV4EXTERNAL            "IPv4External"
#define JIPV6BINDING             "IPv6Binding"
#define JIPV6EXTERNAL            "IPv6External"
#define JIPCHECKURL              "IPCheckUrl"
#define JIPCHECKINTERVAL         "IPCheckInterval"
#define JM17                     "M17"
#define JMMDVM                   "MMDVM"
#define JMODE                    "Mode"
#define JMODULE                  "Module"
#define JMODULES                 "Modules"
#define JNAMES                   "Names"
#define JNXDNIDDB                "NXDN ID DB"
#define JNXDN                    "NXDN"
#define JP25                     "P25"
#define JPIDPATH                 "PidPath"
#define JPORT                    "Port"
#define JREFLECTORID             "ReflectorID"
#define JREFRESHMIN              "RefreshMin"
#define JREGISTRATIONDESCRIPTION "RegistrationDescription"
#define JREGISTRATIONID          "RegistrationID"
#define JREGISTRATIONNAME        "RegistrationName"
#define JRXPORT                  "RxPort"
#define JSPONSOR                 "Sponsor"
#define JSYSOPEMAIL              "SysopEmail"
#define JTRANSCODER              "Transcoder"
#define JCALLINGHOME             "CallingHome"
#define JTXPORT                  "TxPort"
#define JURF                     "URF"
#define JENABLEDGID              "EnableDGID"
#define JURL                     "URL"
#define JUSRP                    "USRP"
#define JWEBSOCKET               "WebSocket"
#define JDASHBOARD               "Dashboard"
#define JDHT                     "DHT"
#define JAPRS                    "APRS"
#define JPRIVATE                 "Private"
#define JACCESS                  "Access"
#define JWHITELISTPATH           "WhitelistPath"
#define JYSF                     "YSF"
#define JYSFTXRXDB               "YSF TX/RX DB"
#define JMMDVMCLIENT             "MMDVMClient"
#define JSVXREFLECTOR            "SvxReflector"
#define JSVXSERVER               "SVXServer"
#define JPLUGINS                 "Plugins"
#define JDCSCLIENT               "DCSClient"
#define JOPENBRIDGE              "OpenBridge"

// PrivateCalls of a connection to a DMR network: true, false or "in", which is true but takes
// no station that is known nowhere
// TG<number>; anything else that begins with TG may be the callsign of a login
static bool isTGKey(const std::string &key)
{
	return key.size() > 2 && 0 == key.compare(0, 2, "TG") && std::all_of(key.begin() + 2, key.end(), [](unsigned char c) { return std::isdigit(c); });
}

static bool isPrivateIn(const std::string &value)
{
	return value.size() == 2 && std::tolower((unsigned char)value[0]) == 'i' && std::tolower((unsigned char)value[1]) == 'n';
}

static void setPrivateCalls(nlohmann::json &data, bool isIn, bool on, const std::string &calls, const std::string &in)
{
	data[calls] = isIn || on;
	data[in] = isIn;
}

static void setPrivateIds(nlohmann::json &data, const std::string &value, const std::string &ids)
{
	std::vector<std::string> bad;
	std::string list;
	for (const auto &id : CPrivateIds::Parse(value, bad))
		list += (list.empty() ? "" : ",") + id;
	for (const auto &id : bad)
		std::cerr << "ERROR: PrivateIds: " << id << " is no DMR ID and no pattern (262993, 262???, 262*), ignored" << std::endl;
	data[ids] = list;
}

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

// the credential backends this build has, see the Makefile and CredentialStore.h
static bool CredBackendBuilt(const std::string &backend)
{
#ifdef CRED_SQLITE
	if (backend == "sqlite")
		return true;
#endif
#ifdef CRED_MYSQL
	if (backend == "mysql")
		return true;
#endif
#ifdef CRED_PGSQL
	if (backend == "postgresql")
		return true;
#endif
	(void)backend;	// no backend built in
	return false;
}

// [Credentials] and [Access]: a program (checkProgram) or a database that this build has, and a
// table name that can go into the SQL text
static void CheckDatabase(const std::string &section, const std::string &backend, const std::string &table, bool &rval)
{
	const bool database = backend != "ini" && backend != "api";
	if (database && backend != "sqlite" && backend != "mysql" && backend != "postgresql")
	{
		std::cerr << "ERROR: [" << section << "] Backend must be ini, sqlite, mysql, postgresql or api" << std::endl;
		rval = true;
	}
	else if (database && !CredBackendBuilt(backend))
	{
		std::cerr << "ERROR: [" << section << "] Backend = " << backend << ", but this urfd was built without it (install its client library and rebuild)" << std::endl;
		rval = true;
	}
	if (table.empty() || table.size() > 64 || !std::all_of(table.begin(), table.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; }))
	{
		std::cerr << "ERROR: [" << section << "] Table may only contain letters, digits and '_'" << std::endl;
		rval = true;
	}
}

std::function<bool(CConfigure &, const CIniSections &)> CConfigure::PluginHook;
std::function<std::string(bool v6)> CConfigure::KnownExternalIp;

// a global unicast IPv6 address: not ::, loopback, link-local, unique local
// (fc00::/7) or multicast
static bool IsPublicIPv6(const std::string &s)
{
	struct in6_addr a;
	if (1 != inet_pton(AF_INET6, s.c_str(), &a))
		return false;
	return !IN6_IS_ADDR_UNSPECIFIED(&a) && !IN6_IS_ADDR_LOOPBACK(&a) && !IN6_IS_ADDR_LINKLOCAL(&a)
		&& !IN6_IS_ADDR_SITELOCAL(&a) && !IN6_IS_ADDR_MULTICAST(&a) && !IN6_IS_ADDR_V4MAPPED(&a)
		&& (a.s6_addr[0] & 0xfe) != 0xfc;
}

CConfigure::CConfigure()
{
	IPv4RegEx = std::regex("^((25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9][0-9]|[0-9])\\.){3,3}(25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9][0-9]|[0-9]){1,1}$", std::regex::extended);
	IPv6RegEx = std::regex("^(([0-9a-fA-F]{1,4}:){7,7}[0-9a-fA-F]{1,4}|([0-9a-fA-F]{1,4}:){1,7}:|([0-9a-fA-F]{1,4}:){1,6}(:[0-9a-fA-F]{1,4}){1,1}|([0-9a-fA-F]{1,4}:){1,5}(:[0-9a-fA-F]{1,4}){1,2}|([0-9a-fA-F]{1,4}:){1,4}(:[0-9a-fA-F]{1,4}){1,3}|([0-9a-fA-F]{1,4}:){1,3}(:[0-9a-fA-F]{1,4}){1,4}|([0-9a-fA-F]{1,4}:){1,2}(:[0-9a-fA-F]{1,4}){1,5}|([0-9a-fA-F]{1,4}:){1,1}(:[0-9a-fA-F]{1,4}){1,6}|:((:[0-9a-fA-F]{1,4}){1,7}|:))$", std::regex::extended);
}

bool CConfigure::ReadData(const std::string &path)
// returns true on failure
{
	bool rval = false;
	ESection section = ESection::none;
	counter = 0;
	SJsonKeys::DB *pdb;
	unsigned tcport = 0;
	unsigned cliInstance = 1;	// [MMDVMClient<n>] being read
	unsigned cliNamed = 0;		// [MMDVMClient.<name>] sections so far, instances 2, 3, ...
	bool cliNumbered = false;	// an [MMDVMClient2] ... [MMDVMClient9] seen
	std::map<unsigned, std::pair<unsigned, std::string>> accessRules;	// [Access] Rule<n>: line, text
	std::map<std::string, SServiceSection> services;	// [Service.<id>], by id
	std::string serviceId;		// the one being read
	std::set<uint32_t> aprsIds;	// of the [APRS] Id<n>
	std::map<std::string, unsigned> tgLines;	// the line of each talkgroup: the first of a module in the file is its primary one
	CIniSections extra;			// the sections urfd does not know, for the plugins
	std::string extraName;
	std::string sectionName;	// the one being read, as written
	std::map<std::string, unsigned> sectionLines;	// each section and its line
	std::map<std::string, std::map<std::string, unsigned>> keyLines;	// the keys of each section and their lines

	data.clear();
	inipath = path;
	std::ifstream cfgfile(path.c_str(), std::ifstream::in);
	if (! cfgfile.is_open()) {
		std::cerr << "ERROR: '" << path << "' was not found!" << std::endl;
		return true;
	}


	std::string line;
	while (std::getline(cfgfile, line))
	{
		if (1 == ++counter)
			DropBom(line);
		trim(line);
		if (3 > line.size())
			continue;	// can't be anything
		if ('#' == line.at(0) || ';' == line.at(0))
			continue;	// skip comments

		// check for next section
		if ('[' == line.at(0))
		{
			std::string hname(line.substr(1));
			auto pos = hname.find(']');
			if (std::string::npos != pos)
				hname.resize(pos);
			sectionName = hname;
			const auto first = sectionLines.emplace(hname, counter);
			// (a named connection or a service that is there twice is an error, below)
			if (!first.second && 0 != hname.compare(0, 8, "Service.") && 0 != hname.compare(0, 12, "MMDVMClient."))
				std::cout << "WARNING: line #" << counter << ": [" << hname << "] is there a second time (first in line #" << first.first->second << "), both count" << std::endl;
			section = ESection::none;
			if (0 == hname.compare(JNAMES))
				section = ESection::names;
			else if (0 == hname.compare(JIPADDRESSES))
				section = ESection::ip;
			else if (0 == hname.compare(JTRANSCODER))
				section = ESection::tc;
			else if (0 == hname.compare(JCALLINGHOME))
				section = ESection::callinghome;
			else if (0 == hname.compare(JMODULES))
				section = ESection::modules;
			else if (0 == hname.compare(JDPLUS))
				section = ESection::dplus;
			else if (0 == hname.compare(JDEXTRA))
				section = ESection::dextra;
			else if (0 == hname.compare(JG3))
				section = ESection::g3;
			else if (0 == hname.compare(JDMRPLUS))
				section = ESection::dmrplus;
			else if (0 == hname.compare(JMMDVM))
				section = ESection::mmdvm;
			else if (0 == hname.compare(JNXDN))
				section = ESection::nxdn;
			else if (0 == hname.compare(JXLXPEER) || 0 == hname.compare(JBRANDMEISTER))
				section = ESection::bm;
			else if (0 == hname.compare(JYSF))
				section = ESection::ysf;
			else if (0 == hname.compare(JDCS))
				section = ESection::dcs;
			else if (0 == hname.compare(JP25))
				section = ESection::p25;
			else if (0 == hname.compare(JM17))
				section = ESection::m17;
			else if (0 == hname.compare(JUSRP))
				section = ESection::usrp;
			else if (0 == hname.compare(JURF))
				section = ESection::urf;
			else if (0 == hname.compare(JDMRIDDB))
				section = ESection::dmrid;
			else if (0 == hname.compare(JNXDNIDDB))
				section = ESection::nxdnid;
			else if (0 == hname.compare(JYSFTXRXDB))
				section = ESection::ysffreq;
			else if (MmdvmClientInstance(hname))
			{
				section = ESection::mmdvmclient;
				cliInstance = MmdvmClientInstance(hname);
				if (cliInstance > 1)
					cliNumbered = true;
				if (cliInstance > 1 && cliNamed)
				{
					std::cerr << "ERROR: [" << hname << "] next to named [MMDVMClient.<name>] sections: use one of the two ways" << std::endl;
					rval = true;
					section = ESection::none;
				}
			}
			else if (0 == hname.compare(0, 12, "MMDVMClient.") && hname.size() > 12)
			{
				// a named connection: the next instance from 2 on
				const std::string cname = hname.substr(12);
				bool ok = std::all_of(cname.begin(), cname.end(), [](char c) { return std::isalnum((unsigned char)c) || c == '-' || c == '_'; });
				for (unsigned n = 2; ok && n < 2 + cliNamed; n++)
				{
					std::string other = data[MmdvmClientNameKey(n)].get<std::string>(), a = hname;
					for (auto &c : other) c = char(std::tolower((unsigned char)c));
					for (auto &c : a) c = char(std::tolower((unsigned char)c));
					if (other == a)
					{
						std::cerr << "ERROR: [" << hname << "] is there twice" << std::endl;
						ok = false;
					}
				}
				if (!ok || cliNumbered || cliNamed + 1 >= MMDVMCLI_MAX_INSTANCES)
				{
					if (ok)
						std::cerr << "ERROR: [" << hname << "] " << (cliNumbered ? "next to numbered [MMDVMClient2] ... sections: use one of the two ways" : "is one MMDVMClient connection too many") << std::endl;
					else if (!std::all_of(cname.begin(), cname.end(), [](char c) { return std::isalnum((unsigned char)c) || c == '-' || c == '_'; }))
						std::cerr << "ERROR: [" << hname << "]: a connection's name has letters, digits, '-' and '_' only" << std::endl;
					rval = true;
					section = ESection::none;
				}
				else
				{
					section = ESection::mmdvmclient;
					cliInstance = 2 + cliNamed++;
					data[MmdvmClientNameKey(cliInstance)] = hname;
					data[MmdvmClientKeys(cliInstance).enable] = true;	// unless Enable says otherwise
				}
			}
			else if (0 == hname.compare("Echo"))
				section = ESection::echo;
			else if (0 == hname.compare(JSVXREFLECTOR))
				section = ESection::svx;
			else if (0 == hname.compare(JSVXSERVER))
				section = ESection::svxserver;
			else if (0 == hname.compare(JPLUGINS))
				section = ESection::plugins;
			else if (0 == hname.compare(JFILES))
				section = ESection::files;
			else if (0 == hname.compare(JWEBSOCKET))
				section = ESection::websocket;
			else if (0 == hname.compare(JDASHBOARD))
				section = ESection::dashboard;
			else if (0 == hname.compare(JDHT))
				section = ESection::dht;
			else if (0 == hname.compare(JAPRS))
				section = ESection::aprs;
			else if (0 == hname.compare(JPRIVATE))
				section = ESection::priv;
			else if (0 == hname.compare(JACCESS))
			{
				section = ESection::access;
				data[g_Keys.access.enable] = true;
			}
			else if (0 == hname.compare(0, 8, "Service."))
			{
				section = ESection::service;
				serviceId = hname.substr(8);
				const bool twice = std::any_of(services.begin(), services.end(), [&](const auto &s) { return 0 == strcasecmp(s.first.c_str(), serviceId.c_str()); });
				if (twice || !IsServiceId(serviceId))
				{
					std::cerr << "ERROR: line #" << counter << ": [" << hname << "] " << (twice ? "is there twice" : "needs a name of letters, digits, '-' and '_'") << std::endl;
					rval = true;
					serviceId.clear();
				}
				else
					services[serviceId].line = counter;
			}
			else if (0 == hname.compare(JDCSCLIENT))
				section = ESection::dcsclient;
			else if (0 == hname.compare(JOPENBRIDGE))
				section = ESection::openbridge;
			else if (0 == hname.compare("YSFClient"))
				section = ESection::ysfclient;
			else if (0 == hname.compare("DExtraClient"))
				section = ESection::dextraclient;
			else if (0 == hname.compare("DPlusClient"))
				section = ESection::dplusclient;
			else if (0 == hname.compare("Admin"))
				section = ESection::admin;
			else if (0 == hname.compare("Credentials"))
				section = ESection::credentials;
			else if (!hname.empty())
			{
				// perhaps a plugin's, see the end
				section = ESection::extra;
				extraName = hname;
				extra[hname];
			}
			else
			{
				std::cerr << "WARNING: unknown ini file section: " << line << std::endl;
			}
			continue;
		}

		// split on first '=' only
		auto eqpos = line.find('=');
		if (eqpos == std::string::npos)
		{
			// not the line itself: it may be a password
			std::cout << "WARNING: line #" << counter << " does not contain an equal sign, skipping" << std::endl;
			continue;
		}
		std::string key(line.substr(0, eqpos));
		rtrim(key);
		bool hash = false;
		const std::string value(IniValueOf(line.substr(eqpos + 1), &hash));
		if (key.empty())
		{
			std::cout << "WARNING: line #" << counter << ": missing key" << std::endl;
			continue;
		}
		// (never the value itself: it may be a password)
		if (hash)
			std::cout << "NOTE: line #" << counter << ": the '#' belongs to the value of " << key << ", a comment needs a space before or after it" << std::endl;
		if (value.size() > 1 && (value.front() == '"' || value.front() == '\'') && value.back() == value.front())
			std::cout << "WARNING: line #" << counter << ": the quotes belong to the value of " << key << ", urfd.ini has none" << std::endl;
		// the last one counts; a plugin's section, [Plugins] Load, the rules and the IDs may repeat or say so themselves
		if (ESection::none != section && ESection::extra != section && ESection::plugins != section)
		{
			const auto first = keyLines[sectionName].emplace(key, counter);
			const bool numbered = (ESection::access == section && 0 == key.compare(0, 4, "Rule")) || (ESection::aprs == section && 0 == key.compare(0, 2, "Id"));
			if (!first.second && !numbered)
			{
				std::cout << "WARNING: line #" << counter << ": [" << sectionName << "] " << key << " is there already in line #" << first.first->second << ", the last one counts" << std::endl;
				first.first->second = counter;
			}
		}
		switch (section)
		{
			case ESection::names:
				if (0 == key.compare(JCALLSIGN))
					data[g_Keys.names.callsign] = value;
				else if (0 == key.compare(JBOOTSTRAP))
					data[g_Keys.names.bootstrap] = value;
				else if (0 == key.compare(JDASHBOARDURL))
					data[g_Keys.names.url] = value;
				else if (0 == key.compare(JSYSOPEMAIL))
					data[g_Keys.names.email] = value;
				else if (0 == key.compare(JCOUNTRY))
					data[g_Keys.names.country] = value.substr(0,2);
				else if (0 == key.compare(JSPONSOR))
					data[g_Keys.names.sponsor] = value;
				else
					badParam(key);
				break;
			case ESection::ip:
				if (0 == key.compare(JIPV4BINDING))
				{
					data[g_Keys.ip.ipv4bind] = value;
				}
				else if (0 == key.compare(JIPV6BINDING))
				{
					data[g_Keys.ip.ipv6bind] = value;
				}
				else if (0 == key.compare(JIPV4EXTERNAL))
				{
					data[g_Keys.ip.ipv4address] = value;
					data[g_Keys.ip.ipv4fixed] = true;
				}
				else if (0 == key.compare(JIPV6EXTERNAL))
				{
					data[g_Keys.ip.ipv6address] = value;
					data[g_Keys.ip.ipv6fixed] = true;
				}
				else if (0 == key.compare(JIPCHECKURL))
					data[g_Keys.ip.checkurl] = value;
				else if (0 == key.compare(JIPCHECKINTERVAL))
					{
					// at most every 30 s: the services are public and limit their callers
					unsigned v = getUnsigned(value, "IP Check Interval", 0, 86400, 300);
					data[g_Keys.ip.checkinterval] = (v && v < 30) ? 30u : v;
				}
				else
					badParam(key);
				break;
			case ESection::callinghome:
				if (0 == key.compare(JENABLE))
					data[g_Keys.callinghome.enable] = getBool(value, key);
				else if (0 == key.compare("Country"))
					data[g_Keys.callinghome.country] = value;
				else if (0 == key.compare("Comment"))
				{
					// the directory takes 100 characters
					data[g_Keys.callinghome.comment] = CutUtf8(value, 100);
				}
				else if (0 == key.compare("Hash"))
				{
					if (!value.empty())	// blank = make one at startup
						data[g_Keys.callinghome.hash] = value;
				}
				else if (0 == key.compare("OverrideIP"))
					data[g_Keys.callinghome.overrideip] = value;
				else if (0 == key.compare("Server"))
					data[g_Keys.callinghome.server] = value;
				else if (0 == key.compare("PushDelay"))
					data[g_Keys.callinghome.pushdelay] = getUnsigned(value, "CallingHome PushDelay", 60, 86400, 300);
				else if (0 == key.compare("Timeout"))
					data[g_Keys.callinghome.timeout] = getUnsigned(value, "CallingHome Timeout", 1, 60, 5);
				else
					badParam(key);
				break;
			case ESection::tc:
				if (0 == key.compare(JPORT))
					data[g_Keys.tc.port] = getUnsigned(value, "Transcoder Port", 0, 40000, 10100);
				else if (0 == key.compare(JBINDINGADDRESS))
					data[g_Keys.tc.bind] = value;
				else if (0 == key.compare(JMODULES))
				{
					std::string m(value);
					std::string lower(value);
					std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
					if (lower == "auto")
					{
						// tcd's Modules decide: any module of [Modules], transcoded while tcd is connected for it
						data[g_Keys.tc.automatic] = true;
						data[g_Keys.tc.modules] = "";
					}
					else
					{
						if (checkModules(m))
						{
							std::cerr << "ERROR: line #" << counter << ": no letters found in transcoder Modules: '" << m << "'" << std::endl;
							rval = true;
						}
						data[g_Keys.tc.modules] = m;
					}
				}
				else if (0 == key.compare("Password"))
					data[g_Keys.tc.password] = value;
				else
					badParam(key);
				break;
			case ESection::modules:
				if (0 == key.compare(JMODULES))
				{
					std::string m(value);
					if (checkModules(m))
					{
						std::cerr << "ERROR: line #" << counter <<  ": no letters found in Modules: '" << m << "'" << std::endl;
						rval = true;
					} else
						data[g_Keys.modules.modules] = m;
				}
				else if (0 == key.compare(0, 11, "Description"))
				{
					if (12 == key.size() && isupper(key[11]))
						data[key] = value;
					else
						badParam(key);
				}
				else if (3 == key.size() && 0 == key.compare(0, 2, "TG") && isupper(key[2]))
					data[ModuleTGKey(key[2])] = getUnsigned(value, key, 1, 16777215, 0);	// the module's talkgroup
				else if (0 == key.compare("HideUnlisted"))
				{
					std::string m;
					for (char c : value)
						if (isalpha((unsigned char)c))
							m += char(toupper((unsigned char)c));
					data[ModuleHideUnlistedKey] = m;
				}
				else if (0 == key.compare("MaxTx"))
					data[ModuleMaxTxKey] = getUnsigned(value, key, 0, 3600, 0);
				else if (6 == key.size() && 0 == key.compare(0, 5, "MaxTx") && isupper(key[5]))
					data[ModuleMaxTxKeyOf(key[5])] = getUnsigned(value, key, 0, 3600, 0);
				else if (10 == key.size() && 0 == key.compare(0, 9, "Protocols") && isupper(key[9]))
					data[ModuleProtocolsKey(key[9])] = value;	// the protocols the module is open to, checked at the end
				else
					badParam(key);
				break;
			case ESection::bm:
				if (0 == key.compare(JPORT))
					data[g_Keys.xlxpeer.port] = getUnsigned(value, "XLXPeer Port", 1024, 65535, 10002);
				else if (0 == key.compare(JENABLE))
					data[g_Keys.xlxpeer.enable] = getBool(value, key);
				else if (0 == key.compare(JCALLSIGN))
					data[g_Keys.xlxpeer.peercallsign] = value;
				else
					badParam(key);
				break;
			case ESection::dcs:
				if (0 == key.compare(JPORT))
					data[g_Keys.dcs.port] = getUnsigned(value, "DCS Port", 1024, 65535, 30051);
				else if (0 == key.compare(JENABLE))
					data[g_Keys.dcs.enable] = getBool(value, key);
				else if (0 == key.compare(JCALLSIGN))
					data[g_Keys.dcs.peercallsign] = value;
				else
					badParam(key);
				break;
			case ESection::dextra:
				if (0 == key.compare(JPORT))
					data[g_Keys.dextra.port] = getUnsigned(value, "DExtra Port", 1024, 65535, 30001);
				else if (0 == key.compare(JENABLE))
					data[g_Keys.dextra.enable] = getBool(value, key);
				else
					badParam(key);
				break;
			case ESection::g3:
				if (0 == key.compare(JENABLE))
					data[g_Keys.g3.enable] = getBool(value, key);
				else
					badParam(key);
				break;
			case ESection::dmrplus:
				if (0 == key.compare(JPORT))
					data[g_Keys.dmrplus.port] = getUnsigned(value, "DMRPlus Port", 1024, 65535, 8880);
				else if (0 == key.compare(JENABLE))
					data[g_Keys.dmrplus.enable] = getBool(value, key);
				else
					badParam(key);
				break;
			case ESection::dplus:
				if (0 == key.compare(JPORT))
					data[g_Keys.dplus.port] = getUnsigned(value, "DPlus Port", 1024, 65535, 20001);
				else if (0 == key.compare(JENABLE))
					data[g_Keys.dplus.enable] = getBool(value, key);
				else
					badParam(key);
				break;
			case ESection::m17:
				if (0 == key.compare(JPORT))
					data[g_Keys.m17.port] = getUnsigned(value, "M17 Port", 1024, 65535, 17000);
				else if (0 == key.compare(JENABLE))
					data[g_Keys.m17.enable] = getBool(value, key);
				else if (0 == key.compare(JCALLSIGN))
				{
					// M17 designator used to interlink with mrefd reflectors
					std::string cs(value);
					for (auto &c : cs) c = toupper(c);
					if (7 == cs.size() && 0 == cs.compare(0, 4, "M17-"))
						data[g_Keys.m17.callsign] = cs;
					else
						std::cerr << "WARNING: [M17] Callsign '" << value << "' is not an M17 reflector designator like M17-XXX, M17 interlinking stays off" << std::endl;
				}
				else
					badParam(key);
				break;
			case ESection::mmdvm:
				if (0 == key.compare(JPORT))
					data[g_Keys.mmdvm.port] = getUnsigned(value, "MMDVM Port", 1024, 65535, 62030);
				else if (0 == key.compare(JDEFAULTID) || 0 == key.compare("FallbackDmrId"))
					data[g_Keys.mmdvm.fallbackdmrid] = getUnsigned(value, "MMDVM FallbackDmrId", 0, 999999999, 0);
				else if (0 == key.compare(JENABLE))
					data[g_Keys.mmdvm.enable] = getBool(value, key);
				else if (0 == key.compare("TGs"))
					data["mmdvmAutoTGs"] = value;	// auto[,TS<1|2>]: every module with a talkgroup, resolved below
				else if (0 == key.compare("TS1") || 0 == key.compare("TS2"))
					tgLines["mmdvm" + key] = counter, data["mmdvm" + key] = value;	// the modules' talkgroups on this timeslot, resolved below
				else if (isTGKey(key))
					tgLines["mmdvm" + key] = counter, data["mmdvm" + key] = getTGModule(value, key);  // TG mapping: TG<N> = <Module>[,TS<1|2>]
				else if (0 == key.compare("BlockProtocols"))
					data["mmdvmBlockProtocols"] = value;
				else if (0 == key.compare("RequireAuth"))
					data[g_Keys.mmdvm.requireauth] = getBool(value, key);
				else if (0 == key.compare("DynamicTimeout"))
					data[g_Keys.mmdvm.dynamictimeout] = getUnsigned(value, "MMDVM DynamicTimeout", 0, 1440, DMRMMDVM_DYNAMIC_TIMEOUT);	// minutes, 0 = never
				else
				{
					// check if it's a user entry (DMR ID or callsign = password)
					bool isUser = false;
					if (!key.empty())
					{
						// numeric keys are DMR IDs, others are callsigns (some begin with a digit)
						bool isNumeric = std::all_of(key.begin(), key.end(), ::isdigit);
						bool isCallsign = !isNumeric && key.size() >= 3 && (std::isalpha((unsigned char)key[0]) || std::all_of(key.begin(), key.end(), [](unsigned char c) { return std::isalnum(c); }));
						if (isNumeric || isCallsign)
						{
							data["mmdvmUsr_" + key] = value;
							isUser = true;
						}
					}
					if (!isUser)
						badParam(key);
				}
				break;
			case ESection::nxdn:
				if (0 == key.compare(JPORT))
					data[g_Keys.nxdn.port] = getUnsigned(value, "NDXN Port", 1024, 65535, 41400);
				else if (0 == key.compare(JAUTOLINKMODULE))
					setAutolink(JNXDN, g_Keys.nxdn.autolinkmod, value);
				else if (0 == key.compare(JREFLECTORID))
					data[g_Keys.nxdn.reflectorid] = getUnsigned(value, "NXDN ReflectorID", 0, 65535, 0);
				else if (0 == key.compare(JENABLE))
					data[g_Keys.nxdn.enable] = getBool(value, key);
				else if (0 == key.compare("FallbackNxdnId"))
					data[g_Keys.nxdn.fallbacknxdnid] = getUnsigned(value, "NXDN FallbackNxdnId", 0, 65535, 0);
				else if (0 == key.compare("ModuleDstIdBase"))
					data[g_Keys.nxdn.moduledstidbase] = getUnsigned(value, "NXDN ModuleDstIdBase", 0, 65509, 0);
				else
					badParam(key);
				break;
			case ESection::p25:
				if (0 == key.compare(JPORT))
					data[g_Keys.p25.port] = getUnsigned(value, "P25 Port", 1024, 65535, 41000);
				else if (0 == key.compare(JAUTOLINKMODULE))
					setAutolink(JP25, g_Keys.p25.autolinkmod, value);
				else if (0 == key.compare(JREFLECTORID))
					data[g_Keys.p25.reflectorid] = getUnsigned(value, "P25 ReflectorID", 0, 16777215, 0);
				else if (0 == key.compare(JENABLE))
					data[g_Keys.p25.enable] = getBool(value, key);
				else
					badParam(key);
				break;
			case ESection::urf:
				if (0 == key.compare(JPORT))
					data[g_Keys.urf.port] = getUnsigned(value, "URF Port", 1024, 65535, 10017);
				else if (0 == key.compare(JENABLE))
					data[g_Keys.urf.enable] = getBool(value, key);
				else if (0 == key.compare("InterlinkVersion"))
					data[g_Keys.urf.interlinkversion] = getUnsigned(value, "URF InterlinkVersion", 3, 4, 4);
				else
					badParam(key);
				break;
			case ESection::usrp:
				if (0 == key.compare(JENABLE))
					data[g_Keys.usrp.enable] = getBool(value, key);
				else if (0 == key.compare(JIPADDRESS))
					data[g_Keys.usrp.ip] = value;
				else if (0 == key.compare(JTXPORT))
					data[g_Keys.usrp.txport] = getUnsigned(value, "USRP TxPort", 1024, 65535, 32000);
				else if (0 == key.compare(JRXPORT))
					data[g_Keys.usrp.rxport] = getUnsigned(value, "USRP RxPort", 1024, 65535, 34000);
				else if (0 == key.compare(JMODULE))
				{
					if (!value.empty())
						data[g_Keys.usrp.module] = std::string(1, char(std::toupper((unsigned char)value[0])));
				}
				else if (0 == key.compare(JCALLSIGN))
					data[g_Keys.usrp.callsign] = value;
				else if (0 == key.compare(JFILEPATH))
					data[g_Keys.usrp.filepath] = value;
				else if (0 == key.compare("RxGain"))
					data[g_Keys.usrp.rxgain] = getGain(value, "USRP RxGain");
				else if (0 == key.compare("TxGain"))
					data[g_Keys.usrp.txgain] = getGain(value, "USRP TxGain");
				else
					badParam(key);
				break;
			case ESection::ysf:
				if (0 == key.compare(JPORT))
					data[g_Keys.ysf.port] = getUnsigned(value, "YSF Port", 1024, 65535, 42000);
				else if (0 == key.compare(JAUTOLINKMODULE))
					setAutolink(JYSF, g_Keys.ysf.autolinkmod, value);
				else if (0 == key.compare(JENABLEDGID))
					data[g_Keys.ysf.enabledgid] = getBool(value, key);
				else if (0 == key.compare("DGIDReturn"))
					data[g_Keys.ysf.dgidreturn] = getUnsigned(value, "YSF DGIDReturn", 0, 1440, 0);	// minutes, 0 = never
				else if (0 == key.compare(JDEFAULTTXFREQ))
					data[g_Keys.ysf.defaulttxfreq] = getUnsigned(value, "YSF DefaultTxFreq", 40000000, 2600000000, 439000000);
				else if (0 == key.compare(JDEFAULTRXFREQ))
					data[g_Keys.ysf.defaultrxfreq] = getUnsigned(value, "YSF DefaultRxFreq", 40000000, 2600000000, 439000000);
				else if (0 == key.compare(JREGISTRATIONID))
					data[g_Keys.ysf.ysfreflectordb.id] = getUnsigned(value, "YSF RegistrationID", 0, 9999999, 0);
				else if (0 == key.compare(JREGISTRATIONNAME))
				{
					std::string name(value);
					if (name.size() > 13) name.resize(13);
					data[g_Keys.ysf.ysfreflectordb.name] = name;
				}
				else if (0 == key.compare(JREGISTRATIONDESCRIPTION))
				{
					std::string desc(value);
					if (desc.size() > 16) desc.resize(16);
					data[g_Keys.ysf.ysfreflectordb.description] = desc;
				}
				else if (0 == key.compare(JENABLE))
					data[g_Keys.ysf.enable] = getBool(value, key);
				else if (0 == key.compare("VWModules"))
				{
					// the transcoded modules a VW talker reaches YSF on as VW; checked at the end
					std::string m(value);
					checkModules(m);
					data[g_Keys.ysf.vwmodules] = m;
				}
				else
					badParam(key);
				break;
			case ESection::dmrid:
			case ESection::nxdnid:
			case ESection::ysffreq:
				switch (section)
				{
					case ESection::dmrid:   pdb = &g_Keys.dmriddb;   break;
					case ESection::nxdnid:  pdb = &g_Keys.nxdniddb;  break;
					case ESection::ysffreq: pdb = &g_Keys.ysftxrxdb; break;
					default: break;	// only these three come here
				}
				if (0 == key.compare(JURL))
					data[pdb->url] = value;
				else if (0 == key.compare(JMODE))
				{
					if ((0==value.compare("file")) || (0==value.compare("http")) || (0==value.compare("both")))
						data[pdb->mode] = value;
					else
					{
						std::cout << "WARNING: line #" << counter << ": Mode, '" << value << "' not recognized. Setting to 'http'" << std::endl;
						data[pdb->mode] = "http";
					}
				}
				else if (0 == key.compare(JREFRESHMIN))
					data[pdb->refreshmin] = getUnsigned(value, JREFRESHMIN, 15, 14400, 180);
				else if (0 == key.compare(JFILEPATH))
					data[pdb->filepath] = value;
				else
					badParam(key);
				break;
			case ESection::mmdvmclient:
			{
				const auto ck = MmdvmClientKeys(cliInstance);
				if (0 == key.compare("Enable"))
					data[ck.enable] = getBool(value, key);
				else if (0 == key.compare("MasterAddress"))
					data[ck.address] = value;
				else if (0 == key.compare("MasterPort"))
					data[ck.port] = getUnsigned(value, "MMDVMClient MasterPort", 1024, 65535, 62031);
				else if (0 == key.compare("LocalPort"))
					data[ck.localport] = getUnsigned(value, "MMDVMClient LocalPort", 0, 65535, 0);
				else if (0 == key.compare("DmrId"))
				{
					// in a named section one or two digits are a suffix to [MMDVMClient]'s DmrId
					if (data.contains(MmdvmClientNameKey(cliInstance)) && value.size() <= 2 && std::all_of(value.begin(), value.end(), ::isdigit))
						data[MmdvmClientPrefix(cliInstance) + "DmrIdSuffix"] = value;
					else
						data[ck.dmrid] = getUnsigned(value, "MMDVMClient DmrId", 1, 999999999, 0);
				}
				else if (0 == key.compare("Password"))
					data[ck.password] = value;
				else if (0 == key.compare("Callsign"))
					data[ck.callsign] = value;
				else if (0 == key.compare("Latitude"))
				{
					if (isDecimal(value, "MMDVMClient Latitude"))
						data[ck.latitude] = value;
				}
				else if (0 == key.compare("Longitude"))
				{
					if (isDecimal(value, "MMDVMClient Longitude"))
						data[ck.longitude] = value;
				}
				else if (0 == key.compare("Location"))
					data[ck.location] = value;
				else if (0 == key.compare("Description"))
					data[ck.description] = value;
				else if (0 == key.compare("URL"))
					data[ck.url] = value;
				else if (0 == key.compare("RxFreq"))
					data[ck.rxfreq] = getUnsigned(value, "MMDVMClient RxFreq", 40000000, 2600000000, 439000000);
				else if (0 == key.compare("TxFreq"))
					data[ck.txfreq] = getUnsigned(value, "MMDVMClient TxFreq", 40000000, 2600000000, 439000000);
				else if (0 == key.compare("Software"))
					data[ck.software] = value;
				else if (0 == key.compare("Firmware"))
					data[ck.firmware] = value;
				else if (0 == key.compare("FallbackDmrId"))
					data[ck.fallbackdmrid] = getUnsigned(value, "MMDVMClient FallbackDmrId", 0, 999999999, 0);
				else if (0 == key.compare("BlockProtocols"))
					data[ck.blockprotocols] = value;
				else if (0 == key.compare("BrandMeisterApiKey"))
					data[ck.bmapikey] = value;
				else if (0 == key.compare("Network"))
					data[ck.network] = value;
				else if (0 == key.compare("PrivateCalls"))
					setPrivateCalls(data, isPrivateIn(value), !isPrivateIn(value) && getBool(value, key), ck.privatecalls, ck.privatein);
				else if (0 == key.compare("PrivateIds"))
					setPrivateIds(data, value, ck.privateids);
				else if (0 == key.compare("TS1") || 0 == key.compare("TS2"))
					tgLines[MmdvmClientPrefix(cliInstance) + key] = counter, data[MmdvmClientPrefix(cliInstance) + key] = value;	// the modules' talkgroups on this timeslot, resolved below
				else if (isTGKey(key))
				{
					// TG<number> = <Module>[,TS<1|2>]
					// e.g. TG26363 = F,TS2 or TG26363 = F
					std::string tgkey = MmdvmClientPrefix(cliInstance) + "TG" + key.substr(2);
					tgLines[tgkey] = counter;
					data[tgkey] = getTGModule(value, key);
				}
				else
					badParam(key);
				break;
			}
			case ESection::openbridge:
			{
				const auto &ok = g_Keys.openbridge;
				if (0 == key.compare(JENABLE))
					data[ok.enable] = getBool(value, key);
				else if (0 == key.compare("TargetAddress"))
					data[ok.address] = value;
				else if (0 == key.compare("TargetPort"))
					data[ok.port] = getUnsigned(value, "OpenBridge TargetPort", 1, 65535, 62035);
				else if (0 == key.compare("LocalPort"))
					data[ok.localport] = getUnsigned(value, "OpenBridge LocalPort", 1, 65535, 62035);
				else if (0 == key.compare("NetworkId"))
					data[ok.networkid] = getUnsigned(value, "OpenBridge NetworkId", 1, 4294967295U, 0);
				// an ID that is no number or out of range stays unset, with a warning:
				// 0 would turn the NetworkId default or the PeerId check off
				else if (0 == key.compare("SourceServer"))
				{
					if (unsigned v = getUnsigned(value, "OpenBridge SourceServer", 1000, 9999999, 0))
						data[ok.sourceserver] = v;
				}
				else if (0 == key.compare("PeerId"))
				{
					if (unsigned v = getUnsigned(value, "OpenBridge PeerId", 1, 4294967295U, 0))
						data[ok.peerid] = v;
				}
				else if (0 == key.compare("Passphrase"))
					data[ok.passphrase] = value;
				else if (0 == key.compare("Dialect"))
				{
					std::string d(value);
					for (auto &ch : d) ch = char(std::tolower((unsigned char)ch));
					if (d == "classic" || d == "freedmr")
						data[ok.dialect] = d;
					else
						std::cerr << "WARNING: [" << JOPENBRIDGE << "] Dialect = " << value << ": only classic or freedmr is known, classic it is" << std::endl;
				}
				else if (0 == key.compare("AutoUpgrade"))
					data[ok.autoupgrade] = getBool(value, key);
				else if (0 == key.compare("PreserveSourcePeer"))
					data[ok.preservesourcepeer] = getBool(value, key);
				else if (0 == key.compare("FallbackDmrId"))
					data[ok.fallbackdmrid] = getUnsigned(value, "OpenBridge FallbackDmrId", 0, 16777215, 0);
				else if (0 == key.compare("BlockProtocols"))
					data[ok.blockprotocols] = value;
				else if (0 == key.compare("Network"))
					data[ok.network] = value;
				else if (0 == key.compare("PrivateCalls"))
					setPrivateCalls(data, isPrivateIn(value), !isPrivateIn(value) && getBool(value, key), ok.privatecalls, ok.privatein);
				else if (0 == key.compare("PrivateIds"))
					setPrivateIds(data, value, ok.privateids);
				else if (0 == key.compare("TGs"))
					data["obpAutoTGs"] = value;	// auto: every module with a talkgroup, resolved below
				else if (0 == key.compare("Modules"))
					tgLines["obpModules"] = counter, data["obpModules"] = value;	// these modules' talkgroups, resolved below
				else if (isTGKey(key))
					tgLines["obp" + key] = counter, data["obp" + key] = getTGModule(value, key);	// TG<number> = <Module>
				else
					badParam(key);
				break;
			}
			case ESection::svx:
				if (0 == key.compare(JENABLE))
					data[g_Keys.svx.enable] = getBool(value, key);
				else if (0 == key.compare("Host"))
					data[g_Keys.svx.host] = value;
				else if (0 == key.compare(JPORT))
					data[g_Keys.svx.port] = getUnsigned(value, "SvxReflector Port", 1024, 65535, 5300);
				else if (0 == key.compare(JCALLSIGN))
					data[g_Keys.svx.callsign] = value;
				else if (0 == key.compare("Password"))
					data[g_Keys.svx.password] = value;
				else if (0 == key.compare("BlockProtocols"))
					data[g_Keys.svx.blockprotocols] = value;
				else if (0 == key.compare("RxGain"))
					data[g_Keys.svx.rxgain] = getGain(value, "SvxReflector RxGain");
				else if (0 == key.compare("TxGain"))
					data[g_Keys.svx.txgain] = getGain(value, "SvxReflector TxGain");
				else if (0 == key.compare("Software"))
					data[g_Keys.svx.software] = value;
				else if (0 == key.compare("UdpHeartbeatInterval"))
					data[g_Keys.svx.udpheartbeat] = getUnsigned(value, "SvxReflector UdpHeartbeatInterval", 1, 30, SVX_UDP_KEEPALIVE_PERIOD);	// seconds
				else if (isTGKey(key))
				{
					std::string tgkey = "svxTG" + key.substr(2);
					data[tgkey] = getTGModule(value, key);
				}
				else
					badParam(key);
				break;
			case ESection::svxserver:
				if (0 == key.compare(JENABLE))
					data[g_Keys.svxs.enable] = getBool(value, key);
				else if (0 == key.compare(JPORT))
					data[g_Keys.svxs.port] = getUnsigned(value, "SVXServer Port", 1024, 65535, 5300);
				else if (0 == key.compare("BlockProtocols"))
					data[g_Keys.svxs.blockprotocols] = value;
				else if (0 == key.compare("RxGain"))
					data[g_Keys.svxs.rxgain] = getGain(value, "SVXServer RxGain");
				else if (0 == key.compare("TxGain"))
					data[g_Keys.svxs.txgain] = getGain(value, "SVXServer TxGain");
				else if (0 == key.compare("UdpHeartbeatInterval"))
					data[g_Keys.svxs.udpheartbeat] = getUnsigned(value, "SVXServer UdpHeartbeatInterval", 1, 30, SVXS_UDP_KEEPALIVE_PERIOD);	// seconds
				else if (0 == key.compare("TGs"))
					data["svxsAutoTGs"] = value;	// auto: every module, resolved below
				else if (isTGKey(key))
				{
					std::string tgkey = "svxsTG" + key.substr(2);
					data[tgkey] = getTGModule(value, key);
				}
				else
				{
					// Everything else is a user/password pair: Callsign = Password
					std::string userkey = "svxsUser_" + key;
					data[userkey] = value;
				}
				break;
			case ESection::plugins:
				if (0 == key.compare("Load"))
				{
					if (!data.contains(g_Keys.plugins.load))
						data[g_Keys.plugins.load] = nlohmann::json::array();
					data[g_Keys.plugins.load].push_back(value);
				}
				else
					badParam(key);
				break;
			case ESection::extra:
				// (a plugin looks for true)
				extra[extraName].emplace_back(key, 0 == key.compare(JENABLE) && IniBool(value) ? "true" : value);
				break;
			case ESection::ysfclient:
				if (0 == key.compare(JENABLE))
					data[g_Keys.ysfclient.enable] = getBool(value, key);
				else if (0 == key.compare(JCALLSIGN))
					data[g_Keys.ysfclient.callsign] = value;
				else if (0 == key.compare("BlockProtocols"))
					data[g_Keys.ysfclient.blockprotocols] = value;
				else if (0 == key.compare(0, 3, "Map"))
				{
					std::string mapkey = "ysfClientMap" + key.substr(3);
					data[mapkey] = value;
				}
				else
					badParam(key);
				break;
			case ESection::dplusclient:
				if (0 == key.compare(JENABLE))
					data[g_Keys.dplusclient.enable] = getBool(value, key);
				else if (0 == key.compare(JCALLSIGN))
					data[g_Keys.dplusclient.callsign] = value;
				else if (0 == key.compare("BlockProtocols"))
					data[g_Keys.dplusclient.blockprotocols] = value;
				else if (0 == key.compare(0, 3, "Map"))
				{
					std::string mapkey = "dplusClientMap" + key.substr(3);
					data[mapkey] = value;
				}
				else
					badParam(key);
				break;
			case ESection::dextraclient:
				if (0 == key.compare(JENABLE))
					data[g_Keys.dextraclient.enable] = getBool(value, key);
				else if (0 == key.compare(JCALLSIGN))
					data[g_Keys.dextraclient.callsign] = value;
				else if (0 == key.compare("BlockProtocols"))
					data[g_Keys.dextraclient.blockprotocols] = value;
				else if (0 == key.compare(0, 3, "Map"))
				{
					std::string mapkey = "dextraClientMap" + key.substr(3);
					data[mapkey] = value;
				}
				else
					badParam(key);
				break;
			case ESection::dcsclient:
				if (0 == key.compare(JENABLE))
					data[g_Keys.dcsclient.enable] = getBool(value, key);
				else if (0 == key.compare(JCALLSIGN))
					data[g_Keys.dcsclient.callsign] = value;
				else if (0 == key.compare("BlockProtocols"))
					data[g_Keys.dcsclient.blockprotocols] = value;
				else if (0 == key.compare(0, 3, "Map"))
				{
					// Map<N> = <Host>,<Port>,<RemoteModule>,<LocalModule>
					std::string mapkey = "dcsClientMap" + key.substr(3);
					data[mapkey] = value;
				}
				else
					badParam(key);
				break;
			case ESection::admin:
				if (0 == key.compare(JENABLE))
					data[g_Keys.admin.enable] = getBool(value, key);
				else if (0 == key.compare(JPORT))
					data[g_Keys.admin.port] = getUnsigned(value, "Admin Port", 1024, 65535, 10101);
				else if (0 == key.compare("User"))
					data[g_Keys.admin.user] = value;
				else if (0 == key.compare("Password"))
					data[g_Keys.admin.password] = value;
				else if (0 == key.compare(JBINDINGADDRESS))
					data[g_Keys.admin.bindaddress] = value;
				else
					badParam(key);
				break;
			case ESection::credentials:
				if (0 == key.compare("Backend"))
					data[g_Keys.cred.backend] = value;
				else if (0 == key.compare("Path"))
					data[g_Keys.cred.path] = value;
				else if (0 == key.compare("Host"))
					data[g_Keys.cred.host] = value;
				else if (0 == key.compare(JPORT))
					data[g_Keys.cred.port] = getUnsigned(value, "Credentials Port", 1, 65535, 0);
				else if (0 == key.compare("Database"))
					data[g_Keys.cred.database] = value;
				else if (0 == key.compare("User"))
					data[g_Keys.cred.user] = value;
				else if (0 == key.compare("Password"))
					data[g_Keys.cred.password] = value;
				else if (0 == key.compare("Table"))
					data[g_Keys.cred.table] = value;
				else if (0 == key.compare("Timeout"))
					data[g_Keys.cred.timeout] = getUnsigned(value, "Credentials Timeout", 1, 30, 3);
				else if (0 == key.compare("CacheTTL"))
					data[g_Keys.cred.cachettl] = getUnsigned(value, "Credentials CacheTTL", 0, 86400, 300);
				else if (0 == key.compare("NegativeTTL"))
					data[g_Keys.cred.negativettl] = getUnsigned(value, "Credentials NegativeTTL", 0, 86400, 60);
				else if (0 == key.compare("CacheSize"))
					data[g_Keys.cred.cachesize] = getUnsigned(value, "Credentials CacheSize", 0, 1000000, 1000);
				else if (0 == key.compare("Service"))
					data[g_Keys.cred.service] = value;
				else
					badParam(key);
				break;
			case ESection::echo:
				if (0 == key.compare(JENABLE))
					data[g_Keys.echo.enable] = getBool(value, key);
				else if (0 == key.compare("Module"))
				{
					if (!value.empty() && std::isalpha((unsigned char)value[0]))
						data[g_Keys.echo.module] = std::string(1, char(std::toupper((unsigned char)value[0])));
				}
				else
					badParam(key);
				break;
			case ESection::files:
				if (0 == key.compare(JPIDPATH))
					data[g_Keys.files.pid] = value;
				else if (0 == key.compare(JWHITELISTPATH))
					data[g_Keys.files.white] = value;
				else if (0 == key.compare(JBLACKLISTPATH))
					data[g_Keys.files.black] = value;
				else if (0 == key.compare(JINTERLINKPATH))
					data[g_Keys.files.interlink] = value;
				else if (0 == key.compare(JG3TERMINALPATH))
					data[g_Keys.files.terminal] = value;
				else
					badParam(key);
				break;
			case ESection::websocket:
				if (0 == key.compare(JENABLE))
					data[g_Keys.ws.enable] = getBool(value, key);
				else if (0 == key.compare(JPORT))
					data[g_Keys.ws.port] = getUnsigned(value, "WebSocket Port", 1024, 65535, 10102);
				else if (0 == key.compare(JBINDINGADDRESS))
					data[g_Keys.ws.bindaddress] = value;
				else if (0 == key.compare("MaxClients"))
					data[g_Keys.ws.maxclients] = getUnsigned(value, "WebSocket MaxClients", 1, 1000, 64);
				else if (0 == key.compare("QueueLength"))
					data[g_Keys.ws.queuelen] = getUnsigned(value, "WebSocket QueueLength", 16, 10000, 256);
				else if (0 == key.compare("PingInterval"))
					data[g_Keys.ws.pinginterval] = getUnsigned(value, "WebSocket PingInterval", 5, 300, 30);
				else if (0 == key.compare("IdleTimeout"))
					data[g_Keys.ws.idletimeout] = getUnsigned(value, "WebSocket IdleTimeout", 10, 3600, 90);
				else
					badParam(key);
				break;
			case ESection::dht:
				if (0 == key.compare(JENABLE))
					data[g_Keys.dht.enable] = getBool(value, key);
				else
					badParam(key);
				break;
			case ESection::aprs:
				if (0 == key.compare(JENABLE))
					data[g_Keys.aprs.enable] = getBool(value, key);
				else if (0 == key.compare(JCALLSIGN))
				{
					std::string cs(value);
					for (auto &c : cs) c = char(std::toupper((unsigned char)c));
					data[g_Keys.aprs.callsign] = cs;
				}
				else if (0 == key.compare("Passcode"))
				{
					// never in a message: it is the password of the callsign on APRS-IS
					if (!value.empty() && value.size() <= 5 && std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isdigit(c); }) && std::stoul(value) <= 32767)
						data[g_Keys.aprs.passcode] = value;
					else
					{
						std::cerr << "ERROR: line #" << counter << ": [" << JAPRS << "] Passcode is a number from 0 to 32767" << std::endl;
						rval = true;
					}
				}
				else if (0 == key.compare("Server"))
					data[g_Keys.aprs.server] = value;
				else if (0 == key.compare(JMODULES))
				{
					std::string m(value);
					checkModules(m);
					data[g_Keys.aprs.modules] = m;
				}
				else if (0 == key.compare("Sources") || (8 == key.size() && 0 == key.compare(0, 7, "Sources") && std::isupper((unsigned char)key[7])))
				{
					std::string list;
					if (aprsSources(value, list))
						rval = true;
					data[7 == key.size() ? g_Keys.aprs.sources : AprsSourcesKeyOf(key[7])] = list;
				}
				else if (0 == key.compare("Precision"))
					data[g_Keys.aprs.precision] = getUnsigned(value, "APRS Precision", 0, 4, 3);
				else if (10 == key.size() && 0 == key.compare(0, 9, "Precision") && std::isupper((unsigned char)key[9]))
					data[AprsPrecisionKeyOf(key[9])] = getUnsigned(value, "APRS " + key, 0, 4, 3);
				else if (0 == key.compare("Ssid"))
					data[g_Keys.aprs.ssid] = getUnsigned(value, "APRS Ssid", 0, 15, 10);
				else if (0 == key.compare("Numbers"))
				{
					ServiceRemarks errors;
					std::string list;
					for (const uint32_t n : ParseNumbers(value, errors))
						list += (list.empty() ? "" : ",") + std::to_string(n);
					data[g_Keys.aprs.numbers] = list;
					for (const auto &e : errors)
					{
						std::cerr << "ERROR: line #" << counter << ": [" << JAPRS << "] " << e.second << std::endl;
						rval = true;
					}
				}
				else if (0 == key.compare("Default"))
				{
					std::string on(value);
					std::transform(on.begin(), on.end(), on.begin(), ::tolower);
					if ("on" == on || "off" == on)
						data[g_Keys.aprs.standard] = ("on" == on);
					else
					{
						std::cerr << "ERROR: line #" << counter << ": [" << JAPRS << "] Default is on or off" << std::endl;
						rval = true;
					}
				}
				else if (0 == key.compare("Interval"))
					data[g_Keys.aprs.interval] = getUnsigned(value, "APRS Interval", kAprsMinInterval, kAprsMaxInterval, 300);
				else if (0 == key.compare("Messages"))
					data[g_Keys.aprs.messages] = getBool(value, key);
				else if (key.size() > 2 && 0 == key.compare(0, 2, "Id") && std::all_of(key.begin() + 2, key.end(), [](unsigned char c) { return std::isdigit(c); }))
				{
					uint32_t id = 0;
					SAprsSettings settings;
					std::string error;
					if (ParseAprsId(value, id, settings, error) && !aprsIds.insert(id).second)
						error = std::to_string(id) + " has a line already";
					if (error.empty())
						data[g_Keys.aprs.ids] = (data.contains(g_Keys.aprs.ids) ? data[g_Keys.aprs.ids].get<std::string>() + "\n" : "") + value;
					else
					{
						std::cerr << "ERROR: line #" << counter << ": [" << JAPRS << "] " << key << ": " << error << std::endl;
						rval = true;
					}
				}
				else if (0 == key.compare("Latitude") || 0 == key.compare("Longitude"))
				{
					// the reflector's object: in range, or a configuration error
					const bool lat = ('L' == key[0] && 'a' == key[1]);
					const double limit = lat ? 90.0 : 180.0;
					if (isDecimal(value, "APRS " + key))
					{
						const double d = std::stod(value);
						if (d < -limit || d > limit)
						{
							std::cerr << "ERROR: line #" << counter << ": [" << JAPRS << "] " << key << " is from " << -limit << " to " << limit << std::endl;
							rval = true;
						}
						else
							data[lat ? g_Keys.aprs.latitude : g_Keys.aprs.longitude] = value;
					}
				}
				else
					badParam(key);
				break;
			case ESection::priv:
				if (0 == key.compare(JENABLE))
					data[g_Keys.priv.enable] = getBool(value, key);
				else if (0 == key.compare("Channels"))
					data[g_Keys.priv.channels] = getUnsigned(value, "Private Channels", 0, kMaxPrivate, 8);
				else if (0 == key.compare("MaxTx"))
					data[g_Keys.priv.maxtx] = getUnsigned(value, "Private MaxTx", 0, 3600, 0);
				else if (0 == key.compare("LocationTimeout"))
					data[g_Keys.priv.locationtimeout] = getUnsigned(value, "Private LocationTimeout", 1, 10080, 1440);
				else if (0 == key.compare("ReplyTimeout"))
					data[g_Keys.priv.replytimeout] = getUnsigned(value, "Private ReplyTimeout", 0, 1440, 10);
				else if (0 == key.compare("Messages"))
					data[g_Keys.priv.messages] = getBool(value, key);
				else if (0 == key.compare("TranslateMessages"))
					data[g_Keys.priv.translatemessages] = getBool(value, key);
				else if (key.size() > 6 && 0 == key.compare(0, 6, "Format") && std::all_of(key.begin() + 6, key.end(), [](unsigned char c) { return std::isdigit(c); }))
				{
					std::string f(value);
					for (auto &c : f) c = char(std::tolower((unsigned char)c));
					const std::string id = key.substr(6);
					if (id.size() > 8 || 0 == std::stoul(id) || std::stoul(id) > 0xFFFFFFU)
						std::cerr << "ERROR: line #" << counter << ": [" << JPRIVATE << "] " << key << ": " << id << " is no DMR ID, left out" << std::endl;
					else if (f == "motorola" || f == "standard")
						data[g_Keys.priv.formats][std::to_string(std::stoul(id))] = f;
					else
						std::cerr << "ERROR: line #" << counter << ": [" << JPRIVATE << "] " << key << " = " << value << ": only motorola or standard is known, left out" << std::endl;
				}
				else if (0 == key.compare("MessageFormat"))
				{
					std::string f(value);
					for (auto &c : f) c = char(std::tolower((unsigned char)c));
					if (f == "motorola" || f == "standard")
						data[g_Keys.priv.messageformat] = f;
					else
						std::cerr << "ERROR: line #" << counter << ": [" << JPRIVATE << "] MessageFormat = " << value << ": only motorola or standard is known, motorola it is" << std::endl;
				}
				else
					badParam(key);
				break;
			case ESection::access:
				if (0 == key.compare("Backend"))
				{
					std::string b(value);
					for (auto &c : b) c = char(std::tolower((unsigned char)c));
					data[g_Keys.access.backend] = b;
				}
				else if (0 == key.compare("Default"))
				{
					std::string d(value);
					for (auto &c : d) c = char(std::tolower((unsigned char)c));
					if (d != "allow" && d != "listen" && d != "deny")
					{
						std::cerr << "ERROR: line #" << counter << ": [" << JACCESS << "] Default = " << value << ": allow, listen or deny" << std::endl;
						rval = true;
					}
					data[g_Keys.access.fallback] = d;
				}
				else if (0 == key.compare("Path"))
					data[g_Keys.access.path] = value;
				else if (0 == key.compare("Host"))
					data[g_Keys.access.host] = value;
				else if (0 == key.compare(JPORT))
					data[g_Keys.access.port] = getUnsigned(value, "Access Port", 1, 65535, 0);
				else if (0 == key.compare("Database"))
					data[g_Keys.access.database] = value;
				else if (0 == key.compare("User"))
					data[g_Keys.access.user] = value;
				else if (0 == key.compare("Password"))
					data[g_Keys.access.password] = value;
				else if (0 == key.compare("Table"))
					data[g_Keys.access.table] = value;
				else if (0 == key.compare("Timeout"))
					data[g_Keys.access.timeout] = getUnsigned(value, "Access Timeout", 1, 30, 3);
				else if (0 == key.compare("Refresh"))
					data[g_Keys.access.refresh] = getUnsigned(value, "Access Refresh", 5, 3600, 60);
				else if (0 == key.compare("Service"))
					data[g_Keys.access.service] = value;
				else if (0 == key.compare("AskTimeout"))
					data[g_Keys.access.asktimeout] = getUnsigned(value, "Access AskTimeout", 100, 30000, 1000);
				else if (0 == key.compare("LoginDays"))
					data[g_Keys.access.logindays] = getUnsigned(value, "Access LoginDays", 1, 365, 30);
				else if (0 == key.compare("LoginNet"))
				{
					std::string nets;
					SAccessNet net;
					int bits6;
					for (const auto &word : SplitProtocolList(value))
						if (ParseLoginNet(word, net, bits6))
							nets += (nets.empty() ? "" : " ") + word;
						else
						{
							std::cerr << "ERROR: line #" << counter << ": Access LoginNet: \"" << word << "\" is no network, ipv6/<48-128> or none" << std::endl;
							rval = true;
						}
					data[g_Keys.access.loginnet] = nets;
				}
				else if (0 == key.compare("OnTimeout"))
				{
					std::string o(value);
					for (auto &c : o) c = char(std::tolower((unsigned char)c));
					if (o != "last" && o != "deny" && o != "allow")
					{
						std::cerr << "ERROR: line #" << counter << ": [" << JACCESS << "] OnTimeout = " << value << ": last, deny or allow" << std::endl;
						rval = true;
					}
					data[g_Keys.access.ontimeout] = o;
				}
				else if (key.size() > 4 && key.size() <= 10 && 0 == key.compare(0, 4, "Rule") && std::all_of(key.begin() + 4, key.end(), [](unsigned char c) { return std::isdigit(c); }))
				{
					if (!accessRules.emplace(unsigned(std::stoul(key.substr(4))), std::make_pair(counter, value)).second)
					{
						std::cerr << "ERROR: line #" << counter << ": [" << JACCESS << "] " << key << " is there twice" << std::endl;
						rval = true;
					}
				}
				else
					badParam(key);
				break;
			case ESection::service:
				if (serviceId.empty())
					break;	// refused above
				if (IsServiceKey(key))
				{
					services[serviceId].keys[key] = value;
					services[serviceId].lines[key] = counter;
				}
				else
					badParam(key);
				break;
			case ESection::dashboard:
				if (0 == key.compare("Motd"))
					data[g_Keys.dashboard.motd] = value;
				else if (0 == key.compare("LastHeard"))
					data[g_Keys.dashboard.lastheard] = getUnsigned(value, "Dashboard LastHeard", 1, 1000, 40);
				else if (0 == key.compare("LastHeardModule"))
					data[g_Keys.dashboard.lastheardmodule] = getUnsigned(value, "Dashboard LastHeardModule", 0, 1000, 10);
				else if (0 == key.compare("Filter"))
					data[g_Keys.dashboard.filter] = getBool(value, key);
				else if (0 == key.compare("Admin"))
					data[g_Keys.dashboard.admin] = getBool(value, key);
				else if (0 == key.compare("Links"))
					data[g_Keys.dashboard.links] = getUnsigned(value, "Dashboard Links", 1, 10000, 100);
				else if (0 == key.compare("Peers"))
					data[g_Keys.dashboard.peers] = getUnsigned(value, "Dashboard Peers", 1, 10000, 100);
				else if (0 == key.compare("LinksIP") || 0 == key.compare("PeersIP"))
				{
					if (value != "HideIP" && value != "ShowLast1ByteOfIP" && value != "ShowLast2ByteOfIP" && value != "ShowLast3ByteOfIP" && value != "ShowFullIP")
						std::cout << "WARNING: line #" << counter << ": " << key << " must be HideIP, ShowLast1ByteOfIP, ShowLast2ByteOfIP, ShowLast3ByteOfIP or ShowFullIP, using HideIP" << std::endl;
					else
						data[key == "LinksIP" ? g_Keys.dashboard.linksip : g_Keys.dashboard.peersip] = value;
				}
				else if (0 == key.compare("IPMask"))
				{
					if (value.size() == 1)
						data[g_Keys.dashboard.ipmask] = value;
					else
						std::cout << "WARNING: line #" << counter << ": IPMask is one character, using *" << std::endl;
				}
				else
					badParam(key);
				break;
			default:
				std::cout << "WARNING: parameter '" << line << "' defined before any [section]" << std::endl;
		}

	}
	cfgfile.close();

	// a file that is named and not there is worth a warning, a default one is not
	std::set<std::string> named;
	for (const std::string *f : { &g_Keys.dmriddb.filepath, &g_Keys.nxdniddb.filepath, &g_Keys.ysftxrxdb.filepath, &g_Keys.files.white, &g_Keys.files.black, &g_Keys.files.interlink, &g_Keys.files.terminal })
		if (data.contains(*f))
			named.insert(*f);
	// what is not there and has a usual value
	setDefaults(keyLines, cliNamed);

	////////////////////////////// check the input
	// Names section
	if (isDefined(ErrorLevel::fatal, JNAMES, JCALLSIGN, g_Keys.names.callsign, rval))
	{
		const auto cs = data[g_Keys.names.callsign].get<std::string>();
		auto RefRegEx = std::regex("^URF([A-Z0-9]){3,3}$", std::regex::extended);
		if (! std::regex_match(cs, RefRegEx))
		{
			std::cerr << "ERROR: [" << JNAMES << ']' << JCALLSIGN << " '" << cs <<  "' is malformed" << std::endl;
			rval = true;
		}
	}

	// the DHT: on unless switched off, and never in a build without it
#ifdef NO_DHT
	if (data.contains(g_Keys.dht.enable) && GetBoolean(g_Keys.dht.enable))
		std::cout << "WARNING: [" << JDHT << ']' << JENABLE << " = true, but this urfd is built without the DHT" << std::endl;
	data[g_Keys.dht.enable] = false;
#else
	if (!data.contains(g_Keys.dht.enable))
		data[g_Keys.dht.enable] = true;
	if (GetBoolean(g_Keys.dht.enable))
		isDefined(ErrorLevel::fatal, JNAMES, JBOOTSTRAP, g_Keys.names.bootstrap, rval);
#endif
	isDefined(ErrorLevel::fatal, JNAMES, JDASHBOARDURL, g_Keys.names.url, rval);
	isDefined(ErrorLevel::mild, JNAMES, JSYSOPEMAIL, g_Keys.names.email, rval);
	isDefined(ErrorLevel::mild, JNAMES, JCOUNTRY, g_Keys.names.country, rval);
	isDefined(ErrorLevel::mild, JNAMES, JSPONSOR, g_Keys.names.sponsor, rval);

	// IP Address section: an external address that is set stays (behind NAT the
	// configured one is meant), else the services of IPCheckUrl tell it, and with
	// IPCheckInterval the reflector asks them again while it runs (ExternalIp.h)
	if (!data.contains(g_Keys.ip.checkurl))
		data[g_Keys.ip.checkurl] = "";
	if (!data.contains(g_Keys.ip.checkinterval))
		data[g_Keys.ip.checkinterval] = 300u;
	const auto ipurls = ExternalIpUrls(data[g_Keys.ip.checkurl].get<std::string>());
	data[g_Keys.ip.ipv4fixed] = data.contains(g_Keys.ip.ipv4fixed);
	data[g_Keys.ip.ipv6fixed] = data.contains(g_Keys.ip.ipv6fixed);
	// ipv4 bind and external
	if (isDefined(ErrorLevel::fatal, JIPADDRESSES, JIPV4BINDING, g_Keys.ip.ipv4bind, rval))
	{
		if (std::regex_match(data[g_Keys.ip.ipv4bind].get<std::string>(), IPv4RegEx))
		{
			if (data.contains(g_Keys.ip.ipv4address))
			{
				auto v4 = data[g_Keys.ip.ipv4address].get<std::string>();
				if (!std::regex_match(v4, IPv4RegEx))
				{
					std::cerr << "ERROR: specified IPv4 external address, " << v4 << ", is malformed" << std::endl;
					rval = true;
				}
			}
			else
			{
				// a reload keeps the address the reflector follows (the section needs a restart)
				std::string ipv4 = KnownExternalIp ? KnownExternalIp(false) : std::string();
				if (ipv4.empty())
					ipv4 = DetectExternalIp(false, ipurls);
				if (std::regex_match(ipv4, IPv4RegEx))
				{
					data[g_Keys.ip.ipv4address] = ipv4;
					std::cout << "External IPv4 address " << ipv4 << " (detected)" << std::endl;
				}
				else if (data[g_Keys.ip.checkinterval].get<unsigned>())
				{
					// no DNS or uplink yet (a boot): the reflector starts, and the
					// address thread asks again every 10 s until a service answers
					data[g_Keys.ip.ipv4address] = "";
					std::cerr << "WARNING: could not detect IPv4 address at this time, asking again every 10 s" << std::endl;
				}
				else
				{
					std::cerr << "ERROR: could not detect IPv4 address at this time (IPCheckInterval = 0 does not ask again)" << std::endl;
					rval = true;
				}
			}
		}
		else
		{
			std::cerr << "ERROR: IPv4 binding address, " << data[g_Keys.ip.ipv4bind].get<std::string>() << ", is malformed" << std::endl;
			rval = true;
		}
	}

	// ipv6 bind and external
	if (data.contains(g_Keys.ip.ipv6bind))
	{
		if (std::regex_match(data[g_Keys.ip.ipv6bind].get<std::string>(), IPv6RegEx))
		{
			if (data.contains(g_Keys.ip.ipv6address))
			{
				auto v6 = data[g_Keys.ip.ipv6address].get<std::string>();
				if (!std::regex_match(v6, IPv6RegEx))
				{
					std::cerr << "ERROR: the specified IPv6 address [" << v6 << "] is malformed" << std::endl;
					rval = true;
				}
			}
			else if (IsPublicIPv6(data[g_Keys.ip.ipv6bind].get<std::string>()))
			{
				// IPv6 has no NAT: a public address bound is the one the stations
				// reach; the services would see the kernel's pick for the request
				// instead, often a SLAAC or privacy address
				data[g_Keys.ip.ipv6address] = data[g_Keys.ip.ipv6bind].get<std::string>();
				data[g_Keys.ip.ipv6fixed] = true;
				std::cout << "External IPv6 address " << data[g_Keys.ip.ipv6address].get<std::string>() << " (the IPv6 binding)" << std::endl;
			}
			else
			{
				// a reload keeps the address the reflector follows (the section needs a restart)
				std::string ipv6 = KnownExternalIp ? KnownExternalIp(true) : std::string();
				if (ipv6.empty())
					ipv6 = DetectExternalIp(true, ipurls);
				if (std::regex_match(ipv6, IPv6RegEx))
				{
					data[g_Keys.ip.ipv6address] = ipv6;
					std::cout << "External IPv6 address " << ipv6 << " (detected)" << std::endl;
				}
				else if (data[g_Keys.ip.checkinterval].get<unsigned>())
				{
					// no DNS or uplink yet (a boot): the reflector starts, and the
					// address thread asks again every 10 s until a service answers
					data[g_Keys.ip.ipv6address] = "";
					std::cerr << "WARNING: could not detect IPv6 address at this time, asking again every 10 s" << std::endl;
				}
				else
				{
					std::cerr << "ERROR: could not detect IPv6 address at this time (IPCheckInterval = 0 does not ask again)" << std::endl;
					rval = true;
				}
			}
		}
		else
		{
			std::cerr << "ERROR: IPv6 binding address, " << data[g_Keys.ip.ipv6bind].get<std::string>() << ", is malformed" << std::endl;
			rval = true;
		}
	}
	else
	{
		data[g_Keys.ip.ipv6bind] = nullptr;
		data[g_Keys.ip.ipv6address] = nullptr;
	}

	// Modules section
	if (isDefined(ErrorLevel::fatal, JMODULES, JMODULES, g_Keys.modules.modules, rval))
	{
		const auto mods(data[g_Keys.modules.modules].get<std::string>());

		// the modules' talkgroups ([Modules] TG<M>): of a configured module, each number once
		std::map<unsigned, char> tgOwner;
		for (char m = 'A'; m <= 'Z'; m++)
		{
			if (!data.contains(ModuleTGKey(m)))
				continue;
			if (std::string::npos == mods.find(m))
			{
				std::cout << "WARNING: [" << JMODULES << "] TG" << m << " is for an unconfigured module. Deleting..." << std::endl;
				data.erase(ModuleTGKey(m));
				continue;
			}
			const unsigned tg = data[ModuleTGKey(m)].get<unsigned>();
			if (tgOwner.count(tg))
			{
				std::cerr << "ERROR: [" << JMODULES << "] TG" << m << " = " << tg << " is the talkgroup of module " << tgOwner[tg] << " already" << std::endl;
				rval = true;
			}
			else
				tgOwner[tg] = m;
		}

		// [MMDVM] and [SVXServer] from the module talkgroups: TS1 / TS2 = <modules>
		// ([MMDVM]), then TGs = auto for every module the section has no TG for yet
		// ([MMDVM] on TS2, or TS1 with "auto,TS1"); TG lines win
		auto mapsModule = [this](const std::string &prefix, char m) {
			for (auto it = data.begin(); it != data.end(); ++it)
				if (it.key().compare(0, prefix.size(), prefix) == 0 && it.key().size() > prefix.size() && std::isdigit((unsigned char)it.key()[prefix.size()])
					&& it.value().is_string() && !it.value().get<std::string>().empty() && it.value().get<std::string>()[0] == m)
					return true;
			return false;
		};
		// <listKey> = <modules> of a section: each module's talkgroup as a TG line
		// "<prefix>TG<number> = <module><suffix>" unless the section maps the
		// module or the number already
		auto resolveModules = [&](const std::string &listKey, const char *sectionName, const std::string &name, const std::string &prefix, const std::string &suffix) {
			if (!data.contains(listKey))
				return;
			const std::string list = data[listKey].get<std::string>();
			data.erase(listKey);
			for (char m : list)
			{
				if (!std::isalpha((unsigned char)m))
					continue;
				m = char(std::toupper((unsigned char)m));
				if (!data.contains(ModuleTGKey(m)))
				{
					std::cerr << "ERROR: [" << sectionName << "] " << name << " = " << list << ": module " << m << " has no talkgroup, give it TG" << m << " = <number> in [" << JMODULES << "]" << std::endl;
					rval = true;
				}
				else if (!mapsModule(prefix + "TG", m) && !data.contains(prefix + "TG" + std::to_string(data[ModuleTGKey(m)].get<unsigned>())))
				{
					const std::string tgKey = prefix + "TG" + std::to_string(data[ModuleTGKey(m)].get<unsigned>());
					data[tgKey] = std::string(1, m) + suffix;
					tgLines[tgKey] = tgLines[listKey];
				}
			}
		};
		for (const char *ts : { "TS1", "TS2" })
			resolveModules(std::string("mmdvm") + ts, JMMDVM, ts, "mmdvm", std::string(",") + ts);
		// [OpenBridge] Modules = <modules>: as TS1 = above without a timeslot
		resolveModules("obpModules", JOPENBRIDGE, "Modules", "obp", "");
		const std::pair<const char *, const char *> autoSections[] = { { "mmdvm", JMMDVM }, { "svxs", JSVXSERVER }, { "obp", JOPENBRIDGE } };
		for (const auto &[prefix, sectionName] : autoSections)
		{
			const std::string key = std::string(prefix) + "AutoTGs";
			if (!data.contains(key))
				continue;
			std::string value = data[key].get<std::string>();
			data.erase(key);
			for (auto &c : value) c = char(std::tolower((unsigned char)c));
			value.erase(std::remove(value.begin(), value.end(), ' '), value.end());
			std::string ts = "TS2";
			const bool mmdvm = (0 == std::string(prefix).compare("mmdvm"));
			if (mmdvm && value == "auto,ts1")
				ts = "TS1";
			else if (value != "auto" && !(mmdvm && value == "auto,ts2"))
			{
				std::cerr << "ERROR: [" << sectionName << "] TGs = " << value << ": only auto" << (mmdvm ? ", auto,TS1 or auto,TS2" : "") << " is known" << std::endl;
				rval = true;
				continue;
			}
			// SVXServer takes transcoded modules only: all of them with [Transcoder] Modules = auto;
			// MMDVM and OpenBridge every module, untranscoded ones carry AMBE+2 alone
			const bool svx = (0 == std::string(prefix).compare("svxs"));
			const bool tcAll = data.contains(g_Keys.tc.automatic) && data[g_Keys.tc.automatic].get<bool>();
			const std::string tcList = data.contains(g_Keys.tc.modules) ? data[g_Keys.tc.modules].get<std::string>() : std::string();
			const std::string tgPrefix = std::string(prefix) + "TG";
			for (char m : mods)
			{
				if (!data.contains(ModuleTGKey(m)) || mapsModule(tgPrefix, m) || (svx && !tcAll && std::string::npos == tcList.find(m)))
					continue;
				const std::string tgKey = tgPrefix + std::to_string(data[ModuleTGKey(m)].get<unsigned>());
				if (!data.contains(tgKey))	// a TG line with this number wins
					data[tgKey] = mmdvm ? std::string(1, m) + "," + ts : std::string(1, m);
			}
			// SVXServer: a module without a talkgroup by the number that links a DMR hotspot
			// to it, 4001 for A to 4026 for Z; another module's number or line wins
			for (char m : svx ? mods : std::string())
			{
				if (data.contains(ModuleTGKey(m)) || mapsModule(tgPrefix, m) || (!tcAll && std::string::npos == tcList.find(m)))
					continue;
				const unsigned tg = 4001u + unsigned(m - 'A');
				if (!tgOwner.count(tg) && !data.contains(tgPrefix + std::to_string(tg)))
					data[tgPrefix + std::to_string(tg)] = std::string(1, m);
			}
		}

		// finally, check the module descriptions
		for (unsigned i=0; i<26; i++)
		{
			if (std::string::npos == mods.find('A'+i))
			{
				if (data.contains(g_Keys.modules.descriptor[i]))
				{
					std::cout << "WARNING: " << g_Keys.modules.descriptor[i] << " defined for an unconfigured module. Deleting..." << std::endl;
					data.erase(g_Keys.modules.descriptor[i]);
				}
			}
			else
			{
				if (! data.contains(g_Keys.modules.descriptor[i]))
				{
					std::string value("Module ");
					value.append(1, 'A'+i);
					data[g_Keys.modules.descriptor[i]] = value;
				}
			}
		}
	}

	// Transcoder section
	if (isDefined(ErrorLevel::fatal, JTRANSCODER, JPORT, g_Keys.tc.port, rval))
	{
		tcport = GetUnsigned(g_Keys.tc.port);
		if (tcport)
		{
			// no Password in [Transcoder]: an empty one (the template has it commented out)
			if (!data.contains(g_Keys.tc.password))
				data[g_Keys.tc.password] = "";
			if (isDefined(ErrorLevel::fatal, JTRANSCODER, JBINDINGADDRESS, g_Keys.tc.bind, rval))
			{
				const auto bind(data[g_Keys.tc.bind].get<std::string>());
				if (!std::regex_match(bind, IPv4RegEx) && !std::regex_match(bind, IPv6RegEx))
				{
					std::cerr << "ERROR: Transcoder bind address [" << bind << "] is malformed" << std::endl;
					rval = true;
				}
				else if (0 != bind.compare(0, 4, "127.") && 0 != bind.compare("::1") && GetString(g_Keys.tc.password).empty())
					std::cout << "WARNING: the transcoder port listens on " << bind << " without a [Transcoder] Password, anyone who reaches it can take over the transcoded modules" << std::endl;
			}
			if (!data.contains(g_Keys.tc.automatic))
				data[g_Keys.tc.automatic] = false;
			if (data[g_Keys.tc.automatic].get<bool>())
			{
				// Modules = auto: every module may be transcoded, tcd's list decides
				data[g_Keys.tc.modules] = GetString(g_Keys.modules.modules);
				std::cout << "[" << JTRANSCODER << "] Modules = auto: a module is transcoded while tcd is connected for it (USRP, SvxReflector and SVXServer modules need tcd to have them)" << std::endl;
			}
			else if (isDefined(ErrorLevel::fatal, JTRANSCODER, JMODULES, g_Keys.tc.modules, rval))
			{
				const auto tcmods(data[g_Keys.tc.modules].get<std::string>());

				// make sure each transcoded module is configured
				const std::string mods(GetString(g_Keys.modules.modules));
				for (auto c : tcmods)
				{
					if (std::string::npos == mods.find(c))
					{
						std::cerr << "ERROR: transcoded module '" << c << "' not found in defined modules" << std::endl;
						rval = true;
					}
				}
			}
		}
		else
		{
			// there is no transcoder
			data[g_Keys.tc.automatic] = false;
			data[g_Keys.tc.modules] = "";
			data[g_Keys.tc.bind] = "";
			data[g_Keys.tc.password] = "";
		}
	}

	// "simple" protocols with only a Port: on without Enable, the Port only when on
	auto portIfOn = [&](const std::string &section, const std::string &enable, const std::string &port)
	{
		if (!data.contains(enable) || data[enable].get<bool>())
			isDefined(ErrorLevel::fatal, section, JPORT, port, rval);
	};
	portIfOn(JDCS, g_Keys.dcs.enable, g_Keys.dcs.port);
	portIfOn(JDEXTRA, g_Keys.dextra.enable, g_Keys.dextra.port);
	portIfOn(JDMRPLUS, g_Keys.dmrplus.enable, g_Keys.dmrplus.port);
	portIfOn(JDPLUS, g_Keys.dplus.enable, g_Keys.dplus.port);
	portIfOn(JM17, g_Keys.m17.enable, g_Keys.m17.port);
	portIfOn(JURF, g_Keys.urf.enable, g_Keys.urf.port);

	// XLXPeer (legacy: Brandmeister)
	if (isDefined(ErrorLevel::fatal, JXLXPEER, JENABLE, g_Keys.xlxpeer.enable, rval))
	{
		if (GetBoolean(g_Keys.xlxpeer.enable))
		{
			isDefined(ErrorLevel::fatal, JXLXPEER, JPORT, g_Keys.xlxpeer.port, rval);
		}
	}

	// G3
	isDefined(ErrorLevel::fatal, JG3, JENABLE, g_Keys.g3.enable, rval);

	// Credentials: optional, the logins of MMDVM, SVXServer (and of plugins) from a database
	{
		// no database by default; a SQLite file sits next to urfd.ini
		const auto slash = inipath.find_last_of('/');
		const std::string dbpath = (std::string::npos == slash ? std::string(".") : inipath.substr(0, slash)) + "/credentials.db";
		const std::pair<const std::string &, nlohmann::json> credDefaults[] = {
			{ g_Keys.cred.backend, "ini" }, { g_Keys.cred.path, dbpath },
			{ g_Keys.cred.host, "localhost" }, { g_Keys.cred.port, 0u }, { g_Keys.cred.database, "urfd" },
			{ g_Keys.cred.user, "urfd" }, { g_Keys.cred.password, "" }, { g_Keys.cred.table, "urfd_credentials" },
			{ g_Keys.cred.timeout, 3u }, { g_Keys.cred.cachettl, 300u }, { g_Keys.cred.negativettl, 60u }, { g_Keys.cred.cachesize, 1000u }, { g_Keys.cred.service, "" } };	// unsigned, for GetUnsigned()
		for (const auto &[key, def] : credDefaults)
		{
			if (!data.contains(key))
				data[key] = def;
		}
		CheckDatabase("Credentials", GetString(g_Keys.cred.backend), GetString(g_Keys.cred.table), rval);
	}
	const bool credDb = (GetString(g_Keys.cred.backend) != "ini");

	// MMDVM
	if (isDefined(ErrorLevel::mild, JMMDVM, JENABLE, g_Keys.mmdvm.enable, rval))
	{
		if (GetBoolean(g_Keys.mmdvm.enable))
		{
			isDefined(ErrorLevel::fatal, JMMDVM, JPORT, g_Keys.mmdvm.port, rval);
			// Validate TG mappings: modules must be configured
			if (data.contains(g_Keys.modules.modules))
			{
				const auto mods(GetString(g_Keys.modules.modules));
				for (auto it = data.begin(); it != data.end(); ++it)
				{
					const std::string &k = it.key();
					if (k.substr(0, 7) == "mmdvmTG")
					{
						std::string val = it.value().get<std::string>();
						if (val.size() >= 1 && std::string::npos == mods.find(val[0]))
						{
							std::cerr << "ERROR: [" << JMMDVM << "] TG" << k.substr(7) << " module " << val[0] << " is not a configured module" << std::endl;
							rval = true;
						}
					}
				}
			}
		}
	}

	// NXDN
	if (GetBoolean(g_Keys.nxdn.enable))
	{
		isDefined(ErrorLevel::fatal, JNXDN, JPORT, g_Keys.nxdn.port, rval);
		checkAutoLink(JNXDN, JAUTOLINKMODULE, g_Keys.nxdn.autolinkmod, rval);
		isDefined(ErrorLevel::fatal, JNXDN, JREFLECTORID, g_Keys.nxdn.reflectorid, rval);
	}

	// P25
	if (GetBoolean(g_Keys.p25.enable))
	{
		isDefined(ErrorLevel::fatal, JP25, JPORT, g_Keys.p25.port, rval);
		checkAutoLink(JP25, JAUTOLINKMODULE, g_Keys.p25.autolinkmod, rval);
		isDefined(ErrorLevel::fatal, JP25, JREFLECTORID, g_Keys.p25.reflectorid, rval);
	}

	// USRP
	if (isDefined(ErrorLevel::fatal, JUSRP, JENABLE, g_Keys.usrp.enable, rval))
	{
		if (GetBoolean(g_Keys.usrp.enable))
		{
			if (tcport)
			{
				if (isDefined(ErrorLevel::fatal, JUSRP, JMODULE, g_Keys.usrp.module, rval))
				{
					if (std::string::npos == GetString(g_Keys.tc.modules).find(GetString(g_Keys.usrp.module).at(0)))
					{
						std::cerr << "ERROR: [" << JUSRP << ']' << JMODULE << " is not a transcoded module" << std::endl;
						rval = true;
					}
				}
				if (isDefined(ErrorLevel::fatal, JUSRP, JIPADDRESS, g_Keys.usrp.ip, rval))
				{
					// check for syntax
					if (! std::regex_match(data[g_Keys.usrp.ip].get<std::string>(), IPv4RegEx))
					{
						std::cerr << "ERROR: [" << JUSRP << ']' << JIPADDRESS " '" << data[g_Keys.usrp.ip] << "' is malformed" << std::endl;
						rval = true;
					}
				}
				isDefined(ErrorLevel::fatal, JUSRP, JTXPORT, g_Keys.usrp.txport, rval);
				isDefined(ErrorLevel::fatal, JUSRP, JRXPORT, g_Keys.usrp.rxport, rval);
				isDefined(ErrorLevel::fatal, JUSRP, JCALLSIGN, g_Keys.usrp.callsign, rval);
				//if (isDefined(ErrorLevel::fatal, JUSRP, JFILEPATH, g_Keys.usrp.filepath, rval))
				if (data.contains(g_Keys.usrp.filepath))
					checkFile(JUSRP, JFILEPATH, data[g_Keys.usrp.filepath]);
			}
			else
			{
				std::cerr << "ERROR: " << JUSRP << " requires a transcoder" << std::endl;
				rval = true;
			}
		}
	}

	// SvxReflector
	if (isDefined(ErrorLevel::mild, JSVXREFLECTOR, JENABLE, g_Keys.svx.enable, rval))
	{
		if (GetBoolean(g_Keys.svx.enable))
		{
			if (tcport)
			{
				isDefined(ErrorLevel::fatal, JSVXREFLECTOR, "Host", g_Keys.svx.host, rval);
				isDefined(ErrorLevel::fatal, JSVXREFLECTOR, JPORT, g_Keys.svx.port, rval);
				isDefined(ErrorLevel::fatal, JSVXREFLECTOR, JCALLSIGN, g_Keys.svx.callsign, rval);
				isDefined(ErrorLevel::fatal, JSVXREFLECTOR, "Password", g_Keys.svx.password, rval);
				// Validate TG mappings: each module must be transcoded
				const auto &jdata = GetData();
				for (auto it = jdata.begin(); it != jdata.end(); ++it)
				{
					const std::string &k = it.key();
					if (k.substr(0, 5) == "svxTG")
					{
						std::string val = it.value().get<std::string>();
						if (val.size() >= 1 && std::string::npos == GetString(g_Keys.tc.modules).find(val[0]))
						{
							std::cerr << "ERROR: [" << JSVXREFLECTOR << "] TG" << k.substr(5) << " module " << val[0] << " is not a transcoded module" << std::endl;
							rval = true;
						}
					}
				}
			}
			else
			{
				std::cerr << "ERROR: " << JSVXREFLECTOR << " requires a transcoder" << std::endl;
				rval = true;
			}
		}
	}

	// SVXServer
	if (isDefined(ErrorLevel::mild, JSVXSERVER, JENABLE, g_Keys.svxs.enable, rval))
	{
		if (GetBoolean(g_Keys.svxs.enable))
		{
			if (tcport)
			{
				isDefined(ErrorLevel::fatal, JSVXSERVER, JPORT, g_Keys.svxs.port, rval);
				// Validate TG mappings: each module must be transcoded
				const auto &jdata = GetData();
				bool hasUsers = false;
				for (auto it = jdata.begin(); it != jdata.end(); ++it)
				{
					const std::string &k = it.key();
					if (k.substr(0, 6) == "svxsTG")
					{
						std::string val = it.value().get<std::string>();
						if (val.size() >= 1 && std::string::npos == GetString(g_Keys.tc.modules).find(val[0]))
						{
							std::cerr << "ERROR: [" << JSVXSERVER << "] TG" << k.substr(6) << " module " << val[0] << " is not a transcoded module" << std::endl;
							rval = true;
						}
					}
					if (k.substr(0, 9) == "svxsUser_")
						hasUsers = true;
				}
				if (!hasUsers && !credDb)
				{
					std::cerr << "ERROR: [" << JSVXSERVER << "] no users configured" << std::endl;
					rval = true;
				}
			}
			else
			{
				std::cerr << "ERROR: " << JSVXSERVER << " requires a transcoder" << std::endl;
				rval = true;
			}
		}
	}

	// CallingHome, only checked when it is switched on
	if (data.contains(g_Keys.callinghome.enable) && GetBoolean(g_Keys.callinghome.enable))
	{
		isDefined(ErrorLevel::mild, JCALLINGHOME, "Country", g_Keys.callinghome.country, rval);
		isDefined(ErrorLevel::mild, JCALLINGHOME, "Comment", g_Keys.callinghome.comment, rval);
		// the dashboard's CreateCode(16) made 16, older ones may differ: just letters and digits
		if (data.contains(g_Keys.callinghome.hash))
		{
			const auto hash = data[g_Keys.callinghome.hash].get<std::string>();
			if (hash.size() > 64 || std::string::npos != hash.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789"))
			{
				std::cerr << "ERROR: [" << JCALLINGHOME << "] Hash must be letters and digits only, at most 64" << std::endl;
				rval = true;
			}
		}
	}

	// Echo
	if (isDefined(ErrorLevel::mild, "Echo", JENABLE, g_Keys.echo.enable, rval))
	{
		if (GetBoolean(g_Keys.echo.enable))
		{
			if (isDefined(ErrorLevel::fatal, "Echo", JMODULE, g_Keys.echo.module, rval))
			{
				if (data.contains(g_Keys.modules.modules))
				{
					const auto mods(GetString(g_Keys.modules.modules));
					const auto echomod = GetString(g_Keys.echo.module);
					if (echomod.size() >= 1 && std::string::npos == mods.find(echomod[0]))
					{
						std::cerr << "ERROR: [Echo] Module '" << echomod[0] << "' is not a configured module" << std::endl;
						rval = true;
					}
				}
			}
		}
	}

	// Admin
	if (isDefined(ErrorLevel::mild, "Admin", JENABLE, g_Keys.admin.enable, rval))
	{
		if (GetBoolean(g_Keys.admin.enable))
		{
			isDefined(ErrorLevel::fatal, "Admin", JPORT, g_Keys.admin.port, rval);
			isDefined(ErrorLevel::fatal, "Admin", "Password", g_Keys.admin.password, rval);
		}
	}

	// WebSocket: optional, every key has a default
	const std::pair<const std::string &, nlohmann::json> wsDefaults[] = {
		{ g_Keys.ws.enable, true }, { g_Keys.ws.port, 10102u }, { g_Keys.ws.bindaddress, "127.0.0.1" },
		{ g_Keys.ws.maxclients, 64u }, { g_Keys.ws.queuelen, 256u }, { g_Keys.ws.pinginterval, 30u }, { g_Keys.ws.idletimeout, 90u } };	// unsigned, for GetUnsigned()
	for (const auto &[key, def] : wsDefaults)
	{
		if (!data.contains(key))
			data[key] = def;
	}

	// Dashboard: optional as well; an IP that is not set is not shown, the admin
	// page logs in only when asked for (the TCP admin socket may be for scripts alone)
	const std::pair<const std::string &, nlohmann::json> dashDefaults[] = {
		{ g_Keys.dashboard.motd, "" }, { g_Keys.dashboard.lastheard, 40u }, { g_Keys.dashboard.lastheardmodule, 10u }, { g_Keys.dashboard.filter, true },
		{ g_Keys.dashboard.links, 100u }, { g_Keys.dashboard.peers, 100u },
		{ g_Keys.dashboard.linksip, "HideIP" }, { g_Keys.dashboard.peersip, "HideIP" }, { g_Keys.dashboard.ipmask, "*" },
		{ g_Keys.dashboard.admin, false } };
	for (const auto &[key, def] : dashDefaults)
	{
		if (!data.contains(key))
			data[key] = def;
	}

	// APRS: off unless switched on, then Callsign and Passcode are needed
	checkAprs(rval);

	// private calls: the defaults of an omitted section or key
	checkPrivate();

	// [Service.<id>]: after [WebSocket], [Private] and the talkgroups
	checkServices(services, rval);
	checkProgram("Credentials", g_Keys.cred.service, "credentials", "api" == GetString(g_Keys.cred.backend), rval);

	// TS1 / TS2 = <modules> in an MMDVMClient section: each module's talkgroup
	// ([Modules] TG<M>) on that timeslot, as if written TG<number> = <module>,TS<n>
	for (unsigned n = 1; n <= MMDVMCLI_MAX_INSTANCES; n++)
	{
		for (const char *ts : { "TS1", "TS2" })
		{
			const std::string key = MmdvmClientPrefix(n) + ts;
			if (!data.contains(key))
				continue;
			const std::string list = data[key].get<std::string>();
			data.erase(key);
			const std::string name = data.contains(MmdvmClientNameKey(n)) ? data[MmdvmClientNameKey(n)].get<std::string>() : MmdvmClientDefaultName(n);
			for (char m : list)
			{
				if (m == ',' || m == ' ' || m == '\t')
					continue;
				m = char(std::toupper((unsigned char)m));
				if (!data.contains(ModuleTGKey(m)))
				{
					std::cerr << "ERROR: [" << name << "] " << ts << " = " << list << ": module " << m << " has no talkgroup, give it TG" << m << " = <number> in [" << JMODULES << "]" << std::endl;
					rval = true;
					continue;
				}
				const std::string tgKey = MmdvmClientPrefix(n) + "TG" + std::to_string(data[ModuleTGKey(m)].get<unsigned>());
				if (data.contains(tgKey))
				{
					std::cerr << "ERROR: [" << name << "] module " << m << "'s talkgroup is mapped twice in this section" << std::endl;
					rval = true;
					continue;
				}
				data[tgKey] = std::string(1, m) + "," + ts;
				tgLines[tgKey] = tgLines[key];
			}
		}
	}

	data["tgLines"] = tgLines;

	// named MMDVMClient connections: what they leave out comes from [MMDVMClient],
	// a DmrId of one or two digits (or a name of digits without a DmrId) is a
	// suffix to [MMDVMClient]'s, and [MMDVMClient] without TGs of its own only
	// gives these shared settings
	if (cliNamed)
	{
		const auto base = MmdvmClientKeys(1);
		for (unsigned n = 2; n < 2 + cliNamed; n++)
		{
			const auto ck = MmdvmClientKeys(n);
			const std::string name = data[MmdvmClientNameKey(n)].get<std::string>();
			// the network with the master: a connection to the same master is in its network
			if (!data.contains(ck.address) && !data.contains(ck.network) && data.contains(base.network))
				data[ck.network] = data[base.network];
			for (const auto &[own, shared] : { std::pair<std::string, std::string>{ ck.address, base.address }, { ck.port, base.port },
					{ ck.password, base.password }, { ck.callsign, base.callsign }, { ck.fallbackdmrid, base.fallbackdmrid },
					{ ck.software, base.software }, { ck.firmware, base.firmware }, { ck.privatecalls, base.privatecalls }, { ck.privatein, base.privatein } })
				if (!data.contains(own) && data.contains(shared))
					data[own] = data[shared];
			// numbers of a network's services: only for a connection in the same one
			auto network = [&](const SJsonKeys::MMDVMCLIENT &k) {
				return MmdvmClientNetwork(data.contains(k.network) ? GetString(k.network) : "", data.contains(k.address) ? GetString(k.address) : "");
			};
			if (!data.contains(ck.privateids) && data.contains(base.privateids) && network(ck) == network(base))
				data[ck.privateids] = data[base.privateids];
			const std::string suffixKey = MmdvmClientPrefix(n) + "DmrIdSuffix";
			std::string suffix;
			if (data.contains(suffixKey))
			{
				suffix = data[suffixKey].get<std::string>();
				data.erase(suffixKey);
			}
			else if (!data.contains(ck.dmrid))
			{
				const std::string cname = name.substr(12);
				if (std::all_of(cname.begin(), cname.end(), ::isdigit))
				{
					if (cname.size() <= 2)
						suffix = cname;
					else if (cname.size() >= 6 && cname.size() <= 9)
						data[ck.dmrid] = std::stoul(cname);
				}
			}
			if (!suffix.empty())
			{
				if (!data.contains(base.dmrid))
				{
					std::cerr << "ERROR: [" << name << "] DmrId suffix " << suffix << " needs a DmrId in [MMDVMClient]" << std::endl;
					rval = true;
				}
				else
				{
					const unsigned long id = std::stoul(std::to_string(data[base.dmrid].get<unsigned>()) + suffix);
					if (id > 999999999)
					{
						std::cerr << "ERROR: [" << name << "] DmrId " << id << " is too long" << std::endl;
						rval = true;
					}
					else
						data[ck.dmrid] = unsigned(id);
				}
			}
		}
		const std::string baseTG = MmdvmClientPrefix(1) + "TG";
		bool baseHasTG = false;
		for (auto it = data.begin(); it != data.end() && !baseHasTG; ++it)
			baseHasTG = it.key().compare(0, baseTG.size(), baseTG) == 0 && it.key().size() > baseTG.size() && std::isdigit((unsigned char)it.key()[baseTG.size()]);
		if (!baseHasTG)
			data[base.enable] = false;	// a connection of its own only with TGs of its own
	}

	// MMDVMClient, the named ones or MMDVMClient2 ... MMDVMClient9
	{
		struct SUsed { std::string network, name; };
		std::map<std::string, SUsed> usedTG, usedId;	// "<network>/<TG or DMR ID>" -> first user
		// TG mappings: the module must exist; without transcoding only AMBE+2 (DMR,
		// YSF, NXDN) crosses it, the other modes stay local
		const auto tcmods(tcport ? GetString(g_Keys.tc.modules) : std::string());
		const auto mods(data.contains(g_Keys.modules.modules) ? GetString(g_Keys.modules.modules) : std::string());
		auto checkTGs = [&](const std::string &tgPrefix, const std::string &name, const std::string &network) {
			for (auto it = data.begin(); it != data.end(); ++it)
			{
				const std::string &k = it.key();
				if (k.compare(0, tgPrefix.size(), tgPrefix) != 0 || k.size() == tgPrefix.size() || !std::isdigit((unsigned char)k[tgPrefix.size()]))
					continue;
				const std::string tg = k.substr(tgPrefix.size());
				std::string val = it.value().get<std::string>();
				if (val.size() >= 1 && std::string::npos == mods.find(val[0]))
				{
					std::cerr << "ERROR: [" << name << "] TG" << tg << " module " << val[0] << " is not a configured module" << std::endl;
					rval = true;
				}
				else if (val.size() >= 1 && std::string::npos == tcmods.find(val[0]))
					std::cout << "NOTE: [" << name << "] TG" << tg << " is on module " << val[0] << ", which is not transcoded: only DMR, YSF and NXDN reach it and come from it" << std::endl;
				const std::string tgKey = network + "/" + tg;
				if (usedTG.count(tgKey))
				{
					std::cerr << "ERROR: [" << name << "] TG" << tg << " is mapped by [" << usedTG[tgKey].name << "] in the same network " << network << " already" << std::endl;
					rval = true;
				}
				else
					usedTG[tgKey] = { network, name };
			}
		};
		for (unsigned n = 1; n <= MMDVMCLI_MAX_INSTANCES; n++)
		{
			const auto ck = MmdvmClientKeys(n);
			const std::string name = data.contains(MmdvmClientNameKey(n)) ? data[MmdvmClientNameKey(n)].get<std::string>() : MmdvmClientDefaultName(n);
			if (n > 1 && !data.contains(ck.enable))
				continue;	// no such section
			if (n == 1 && cliNamed && !GetBoolean(ck.enable))
				continue;	// only the shared settings of the named ones
			if (!isDefined(ErrorLevel::mild, name, JENABLE, ck.enable, rval) || !GetBoolean(ck.enable))
				continue;
			if (data.contains(ck.privateids) && !(data.contains(ck.privatecalls) && GetBoolean(ck.privatecalls)))
				std::cerr << "WARNING: [" << name << "] PrivateIds does nothing without PrivateCalls" << std::endl;
			isDefined(ErrorLevel::fatal, name, "MasterAddress", ck.address, rval);
			if (!data.contains(ck.port))
				data[ck.port] = 62031u;
			isDefined(ErrorLevel::fatal, name, "DmrId", ck.dmrid, rval);
			isDefined(ErrorLevel::fatal, name, "Password", ck.password, rval);
			isDefined(ErrorLevel::fatal, name, "Callsign", ck.callsign, rval);
			// the hotspot says duplex (both timeslots need it): BrandMeister closes a
			// duplex hotspot with RX = TX right after its config (MSTCL)
			{
				const auto base = MmdvmClientKeys(1);
				auto freq = [&](const std::string &own, const std::string &shared) -> unsigned {
					if (data.contains(own))
						return GetUnsigned(own);
					return (n > 1 && data.contains(shared)) ? GetUnsigned(shared) : 0U;
				};
				const unsigned rx = freq(ck.rxfreq, base.rxfreq), tx = freq(ck.txfreq, base.txfreq);
				if (rx && rx == tx)
					std::cerr << "WARNING: [" << name << "] RxFreq = TxFreq: the connection is a duplex hotspot (two timeslots), and BrandMeister refuses one with the same frequency for both; give it a repeater split, e.g. RxFreq = 430412500 and TxFreq = 439812500" << std::endl;
			}
			const std::string network = MmdvmClientNetwork(data.contains(ck.network) ? GetString(ck.network) : "",
				data.contains(ck.address) ? GetString(ck.address) : "");
			// one network gets a hotspot ID and a TG from one connection only
			if (data.contains(ck.dmrid))
			{
				const std::string idKey = network + "/" + std::to_string(GetUnsigned(ck.dmrid));
				if (usedId.count(idKey))
				{
					std::cerr << "ERROR: [" << name << "] DmrId " << GetUnsigned(ck.dmrid) << " is used by [" << usedId[idKey].name << "] in the same network " << network << std::endl;
					rval = true;
				}
				else
					usedId[idKey] = { network, name };
			}
			checkTGs(MmdvmClientPrefix(n) + "TG", name, network);
		}

		// OpenBridge: one more connection into a network, with its TGs among the others
		const auto &ok = g_Keys.openbridge;
		// off without the section, as [MMDVM]: no warning for its Enable then
		if (data.contains(ok.enable) && data[ok.enable].is_boolean() && GetBoolean(ok.enable))
		{
			if (data.contains(ok.privateids) && !(data.contains(ok.privatecalls) && GetBoolean(ok.privatecalls)))
				std::cerr << "WARNING: [" << JOPENBRIDGE << "] PrivateIds does nothing without PrivateCalls" << std::endl;
			isDefined(ErrorLevel::fatal, JOPENBRIDGE, "TargetAddress", ok.address, rval);
			if (!data.contains(ok.port))
				data[ok.port] = 62035u;
			isDefined(ErrorLevel::fatal, JOPENBRIDGE, "NetworkId", ok.networkid, rval);
			isDefined(ErrorLevel::fatal, JOPENBRIDGE, "Passphrase", ok.passphrase, rval);
			if (!data.contains(ok.localport))
				data[ok.localport] = 62035U;
			if (!data.contains(ok.dialect))
				data[ok.dialect] = std::string("classic");
			if (data.contains(ok.passphrase))
			{
				const std::string pass = GetString(ok.passphrase);
				if (pass.size() > 20)
					std::cerr << "WARNING: [" << JOPENBRIDGE << "] Passphrase is longer than 20 characters: HBlink3 and FreeDMR use its first 20 only, HBlink4 all of it; with 20 or fewer it works with all of them" << std::endl;
				if (std::any_of(pass.begin(), pass.end(), [](char ch) { return (unsigned char)ch > 0x7E || (unsigned char)ch < 0x20; }))
					std::cerr << "WARNING: [" << JOPENBRIDGE << "] Passphrase has characters beyond ASCII: the other end may count them otherwise, keep to ASCII" << std::endl;
			}
			// a network given by its address alone is that address: an MMDVMClient into
			// the same network by its host name would count as another one, and calls
			// would go round between them
			if (data.contains(ok.address) && !data.contains(ok.network))
			{
				const std::string a = GetString(ok.address);
				if (!a.empty() && (std::all_of(a.begin(), a.end(), [](char ch) { return std::isdigit((unsigned char)ch) || ch == '.'; }) || a.find(':') != std::string::npos))
					std::cerr << "WARNING: [" << JOPENBRIDGE << "] TargetAddress " << a << " is an address: set Network to the network's name (as in the MMDVMClient connections into it), else urfd takes the address as the network and cannot keep calls from going round between the link and those connections" << std::endl;
			}
			for (const auto *key : { &ok.address, &ok.passphrase })
				if (data.contains(*key) && GetString(*key).empty())
				{
					std::cerr << "ERROR: [" << JOPENBRIDGE << "] " << (key == &ok.address ? "TargetAddress" : "Passphrase") << " is empty" << std::endl;
					rval = true;
				}
			if (data.contains(ok.networkid) && GetUnsigned(ok.networkid) == 0)
			{
				std::cerr << "ERROR: [" << JOPENBRIDGE << "] NetworkId is not a number above 0" << std::endl;
				rval = true;
			}
			// FreeDMR checks the source server of a call: 4 or 5 digits from its list
			// of servers, 6 or 7 a DMR ID it knows (a link may turn FreeDMR by itself)
			const bool maybeFreeDmr = GetString(ok.dialect) == "freedmr" || !data.contains(ok.autoupgrade) || GetBoolean(ok.autoupgrade);
			if (maybeFreeDmr && data.contains(ok.networkid) && !data.contains(ok.sourceserver))
			{
				const auto digits = std::to_string(GetUnsigned(ok.networkid)).size();
				if (digits < 4 || digits > 7)
					std::cerr << "WARNING: [" << JOPENBRIDGE << "] NetworkId " << GetUnsigned(ok.networkid) << " is FreeDMR's source server of our calls too, and FreeDMR takes 4 to 7 digits only: set SourceServer for a FreeDMR end" << std::endl;
			}
			if (data.contains(ok.peerid) && data.contains(ok.preservesourcepeer) && GetBoolean(ok.preservesourcepeer))
				std::cout << "NOTE: [" << JOPENBRIDGE << "] PeerId and PreserveSourcePeer: an end with a PeerId check of its own takes only our NetworkId" << std::endl;
			const std::string network = MmdvmClientNetwork(data.contains(ok.network) ? GetString(ok.network) : "",
				data.contains(ok.address) ? GetString(ok.address) : "");
			checkTGs("obpTG", JOPENBRIDGE, network);
		}
	}

	// a D-Star or YSF connector that is on without a Map: links can be added on the admin page
	const auto noteNoMap = [this](const std::string &section, const std::string &prefix)
	{
		for (auto it = data.begin(); it != data.end(); ++it)
			if (0 == it.key().compare(0, prefix.size(), prefix))
				return;
		std::cout << "NOTE: [" << section << "] has no Map, it links to nothing until one is added here or on the admin page" << std::endl;
	};

	// DCSClient
	if (isDefined(ErrorLevel::mild, JDCSCLIENT, JENABLE, g_Keys.dcsclient.enable, rval))
	{
		if (GetBoolean(g_Keys.dcsclient.enable))
		{
			isDefined(ErrorLevel::fatal, JDCSCLIENT, JCALLSIGN, g_Keys.dcsclient.callsign, rval);
			noteNoMap(JDCSCLIENT, "dcsClientMap");
		}
	}

	// DExtraClient
	if (isDefined(ErrorLevel::mild, "DExtraClient", JENABLE, g_Keys.dextraclient.enable, rval))
	{
		if (GetBoolean(g_Keys.dextraclient.enable))
		{
			isDefined(ErrorLevel::fatal, "DExtraClient", JCALLSIGN, g_Keys.dextraclient.callsign, rval);
			noteNoMap("DExtraClient", "dextraClientMap");
		}
	}

	// DPlusClient
	if (isDefined(ErrorLevel::mild, "DPlusClient", JENABLE, g_Keys.dplusclient.enable, rval))
	{
		if (GetBoolean(g_Keys.dplusclient.enable))
		{
			isDefined(ErrorLevel::fatal, "DPlusClient", JCALLSIGN, g_Keys.dplusclient.callsign, rval);
			noteNoMap("DPlusClient", "dplusClientMap");
		}
	}

	// YSFClient
	if (isDefined(ErrorLevel::mild, "YSFClient", JENABLE, g_Keys.ysfclient.enable, rval))
	{
		if (GetBoolean(g_Keys.ysfclient.enable))
		{
			isDefined(ErrorLevel::fatal, "YSFClient", JCALLSIGN, g_Keys.ysfclient.callsign, rval);
			noteNoMap("YSFClient", "ysfClientMap");
		}
	}

	// YSF
	portIfOn(JYSF, g_Keys.ysf.enable, g_Keys.ysf.port);
	isDefined(ErrorLevel::mild, JYSF, JENABLEDGID, g_Keys.ysf.enabledgid, rval);
	checkAutoLink(JYSF, JAUTOLINKMODULE, g_Keys.ysf.autolinkmod, rval);
	isDefined(ErrorLevel::fatal, JYSF, JDEFAULTRXFREQ, g_Keys.ysf.defaultrxfreq, rval);
	isDefined(ErrorLevel::fatal, JYSF, JDEFAULTTXFREQ, g_Keys.ysf.defaulttxfreq, rval);
	isDefined(ErrorLevel::mild, JYSF, JREGISTRATIONID, g_Keys.ysf.ysfreflectordb.id, rval);
	isDefined(ErrorLevel::mild, JYSF, JREGISTRATIONNAME, g_Keys.ysf.ysfreflectordb.name, rval);
	isDefined(ErrorLevel::mild, JYSF, JREGISTRATIONDESCRIPTION, g_Keys.ysf.ysfreflectordb.description, rval);
	// VWModules: configured modules only, each once; empty when not set, so readers need no Contains
	{
		const std::string mods(data.contains(g_Keys.modules.modules) ? data[g_Keys.modules.modules].get<std::string>() : std::string());
		std::string kept;
		if (data.contains(g_Keys.ysf.vwmodules))
		{
			for (char m : data[g_Keys.ysf.vwmodules].get<std::string>())
			{
				if (std::string::npos == mods.find(m))
					std::cout << "WARNING: [" << JYSF << "] VWModules: " << m << " is no configured module, ignored" << std::endl;
				else if (std::string::npos == kept.find(m))
					kept += m;
			}
		}
		data[g_Keys.ysf.vwmodules] = kept;
	}

	// Databases
	std::list<std::pair<const std::string, const struct SJsonKeys::DB *>> dbs = {
		{ JDMRIDDB,   &g_Keys.dmriddb   },
		{ JNXDNIDDB,  &g_Keys.nxdniddb  },
		{ JYSFTXRXDB, &g_Keys.ysftxrxdb }
	};
	for ( auto &item : dbs )
	{
		if (isDefined(ErrorLevel::fatal, item.first, JMODE,       item.second->mode,       rval))
		{
			if (ERefreshType::file != GetRefreshType(item.second->mode))
			{
				isDefined(ErrorLevel::fatal, item.first, JURL,        item.second->url,        rval);
				isDefined(ErrorLevel::fatal, item.first, JREFRESHMIN, item.second->refreshmin, rval);
			}
			else
			{
				// not used with a file, but read by the lookup: empty, no error
				if (!data.contains(item.second->url))
					data[item.second->url] = "";
				if (!data.contains(item.second->refreshmin))
					data[item.second->refreshmin] = 0u;
			}
			if (ERefreshType::http != GetRefreshType(item.second->mode))
			{
				if (isDefined(ErrorLevel::fatal, item.first, JFILEPATH,   item.second->filepath,   rval) && (named.count(item.second->filepath) || ERefreshType::file == GetRefreshType(item.second->mode)))
					checkFile(item.first, JFILEPATH, data[item.second->filepath]);
			}
			else if (!data.contains(item.second->filepath))
				data[item.second->filepath] = "";
		}
	}

	// Other files
	isDefined(ErrorLevel::fatal, JFILES, JPIDPATH, g_Keys.files.pid, rval);
	if (isDefined(ErrorLevel::fatal, JFILES, JWHITELISTPATH, g_Keys.files.white, rval) && named.count(g_Keys.files.white))
		checkFile(JFILES, JWHITELISTPATH, data[g_Keys.files.white]);
	if (isDefined(ErrorLevel::fatal, JFILES, JBLACKLISTPATH, g_Keys.files.black, rval) && named.count(g_Keys.files.black))
		checkFile(JFILES, JBLACKLISTPATH, data[g_Keys.files.black]);
	if (isDefined(ErrorLevel::fatal, JFILES, JINTERLINKPATH, g_Keys.files.interlink, rval))
	{
		if (named.count(g_Keys.files.interlink))
			checkFile(JFILES, JINTERLINKPATH, data[g_Keys.files.interlink]);
#ifdef INICHECK
		// urfd itself says so when it loads the file
		if (!GetBoolean(g_Keys.dht.enable))
			checkInterlinkWithoutDht(data[g_Keys.files.interlink]);
#endif
	}
	if (data.contains(g_Keys.g3.enable) && GetBoolean(g_Keys.g3.enable))
	{
		if (isDefined(ErrorLevel::fatal, JFILES, JG3TERMINALPATH, g_Keys.files.terminal, rval) && named.count(g_Keys.files.terminal))
			checkFile(JFILES, JG3TERMINALPATH, data[g_Keys.files.terminal]);
	}

	// Plugins: they read their sections, the rest is unknown
	if (PluginHook)
	{
		if (PluginHook(*this, extra))
			rval = true;
	}
	else
	{
		for (const auto &sec : extra)
			std::cout << "NOTE: [" << sec.first << "] is no section of urfd, perhaps one of a plugin: not checked here" << std::endl;
	}

	// [Access]: after the plugins, whose protocol names count too
	checkAccess(accessRules, rval);
	checkAprsNumbers(rval);

	// [Modules] Protocols<M>: after the plugins, whose names count too
	if (data.contains(g_Keys.modules.modules))
	{
		const auto mods(data[g_Keys.modules.modules].get<std::string>());
		if (data.contains(ModuleHideUnlistedKey))
		{
			std::string kept;
			for (char m : data[ModuleHideUnlistedKey].get<std::string>())
			{
				if (std::string::npos == mods.find(m))
					std::cout << "WARNING: [" << JMODULES << "] HideUnlisted: " << m << " is no configured module, ignored" << std::endl;
				else if (std::string::npos == kept.find(m))
					kept += m;
			}
			data[ModuleHideUnlistedKey] = kept;
		}
		for (char m = 'A'; m <= 'Z'; m++)
		{
			if (data.contains(ModuleMaxTxKeyOf(m)) && std::string::npos == mods.find(m))
			{
				std::cout << "WARNING: [" << JMODULES << "] MaxTx" << m << " is for an unconfigured module. Deleting..." << std::endl;
				data.erase(ModuleMaxTxKeyOf(m));
			}
			const std::string key = ModuleProtocolsKey(m);
			if (!data.contains(key))
				continue;
			if (std::string::npos == mods.find(m))
			{
				std::cout << "WARNING: [" << JMODULES << "] Protocols" << m << " is for an unconfigured module. Deleting..." << std::endl;
				data.erase(key);
				continue;
			}
			const auto names = SplitProtocolList(data[key].get<std::string>());
			if (names.empty())
			{
				std::cerr << "ERROR: [" << JMODULES << "] Protocols" << m << " names no protocol" << std::endl;
				rval = true;
			}
			for (const auto &n : names)
			{
				if (ProtocolNames().count(n))
					continue;
				if (n.size() > 11 && 0 == n.compare(0, 11, "MMDVMClient") && isdigit((unsigned char)n[11]))
				{
					std::cerr << "ERROR: [" << JMODULES << "] Protocols" << m << ": " << n << " is one MMDVMClient connection, here only MMDVMClient (all of them) is known" << std::endl;
					rval = true;
				}
				else if (PluginHook)
				{
					std::cerr << "ERROR: [" << JMODULES << "] Protocols" << m << ": unknown protocol " << n << std::endl;
					rval = true;
				}
				else
					std::cout << "NOTE: [" << JMODULES << "] Protocols" << m << ": " << n << " is no protocol of urfd, perhaps one of a plugin: not checked here" << std::endl;
			}
		}
	}

	checkPorts();
	checkPasswords();
	return rval;
}

// the defaults of the sections and keys that may be left out; those of [WebSocket], [Dashboard],
// [Credentials], [Access], [APRS] and [Private] are with their checks
void CConfigure::setDefaults(const std::map<std::string, std::map<std::string, unsigned>> &keys, bool namedClients)
{
	auto def = [this](const std::string &key, const nlohmann::json &value) {
		if (!data.contains(key))
			data[key] = value;
	};
	// the lists and databases beside urfd.ini
	const auto slash = inipath.find_last_of('/');
	const std::string dir = (std::string::npos == slash ? std::string(".") : inipath.substr(0, slash)) + "/";

	// off without Enable = true; said when the section has other settings
	const auto client = MmdvmClientKeys(1);
	const std::pair<const char *, const std::string &> off[] = {
		{ JCALLINGHOME, g_Keys.callinghome.enable }, { JXLXPEER, g_Keys.xlxpeer.enable }, { JG3, g_Keys.g3.enable }, { JMMDVM, g_Keys.mmdvm.enable },
		{ JUSRP, g_Keys.usrp.enable }, { JSVXREFLECTOR, g_Keys.svx.enable }, { JSVXSERVER, g_Keys.svxs.enable }, { "Echo", g_Keys.echo.enable },
		{ "Admin", g_Keys.admin.enable }, { JMMDVMCLIENT, client.enable }, { JOPENBRIDGE, g_Keys.openbridge.enable },
		{ JDCSCLIENT, g_Keys.dcsclient.enable }, { "DExtraClient", g_Keys.dextraclient.enable }, { "DPlusClient", g_Keys.dplusclient.enable },
		{ "YSFClient", g_Keys.ysfclient.enable } };
	for (const auto &[section, enable] : off)
	{
		if (data.contains(enable))
			continue;
		data[enable] = false;
		// ([MMDVMClient] next to named ones only has what they share, unless it has a talkgroup)
		const auto own = keys.find(section);
		if (own != keys.end() && !(namedClients && 0 == std::string(section).compare(JMMDVMCLIENT)
			&& std::none_of(own->second.begin(), own->second.end(), [](const auto &k) { return 0 == k.first.compare(0, 2, "TG"); })))
			std::cout << "NOTE: [" << section << "] has no Enable = true, it is off" << std::endl;
	}
	// NXDN and P25: on with a Port, too
	const std::tuple<const char *, const std::string &, const std::string &, unsigned> port[] = {
		{ JNXDN, g_Keys.nxdn.enable, g_Keys.nxdn.port, 41400u }, { JP25, g_Keys.p25.enable, g_Keys.p25.port, 41000u } };
	for (const auto &[section, enable, key, number] : port)
	{
		if (!data.contains(enable))
		{
			data[enable] = data.contains(key);
			if (!data.contains(key) && keys.count(section))
				std::cout << "NOTE: [" << section << "] has neither Enable = true nor a Port, it is off" << std::endl;
		}
		def(key, number);
	}

	def(g_Keys.names.bootstrap, "xrf757.openquad.net");
	def(g_Keys.ip.ipv4bind, "0.0.0.0");
	// a tcd on this machine when there is the section, else none
	const bool tcModules = data.contains(g_Keys.tc.modules);
	def(g_Keys.tc.port, keys.count(JTRANSCODER) ? 10100u : 0u);
	def(g_Keys.tc.bind, "127.0.0.1");
	if (!tcModules)
	{
		data[g_Keys.tc.automatic] = true;	// Modules = auto
		data[g_Keys.tc.modules] = "";
	}
	def(g_Keys.dcs.port, 30051u);
	def(g_Keys.dextra.port, 30001u);
	def(g_Keys.dplus.port, 20001u);
	def(g_Keys.dmrplus.port, 8880u);
	def(g_Keys.m17.port, 17000u);
	def(g_Keys.urf.port, 10017u);
	def(g_Keys.xlxpeer.port, 10002u);
	def(g_Keys.mmdvm.port, 62030u);
	def(g_Keys.svx.port, 5300u);
	def(g_Keys.svxs.port, 5300u);
	def(g_Keys.usrp.rxport, 34000u);
	def(g_Keys.usrp.txport, 32000u);
	def(g_Keys.admin.port, 10101u);

	// YSF: the name as setup.sh made it, the ID from it, so it stays the same
	def(g_Keys.ysf.port, 42000u);
	def(g_Keys.ysf.enabledgid, false);
	def(g_Keys.ysf.defaultrxfreq, 446500000u);
	def(g_Keys.ysf.defaulttxfreq, 446500000u);
	const std::string callsign = data.contains(g_Keys.names.callsign) ? data[g_Keys.names.callsign].get<std::string>() : std::string("URF");
	const std::string country = data.contains(g_Keys.names.country) ? data[g_Keys.names.country].get<std::string>() : std::string();
	def(g_Keys.ysf.ysfreflectordb.name, ((country.empty() ? "" : country + " ") + callsign).substr(0, 13));
	def(g_Keys.ysf.ysfreflectordb.description, "URF Reflector");
	uint32_t id = 0;
	for (unsigned char c : callsign)
		id = id * 31 + c;
	def(g_Keys.ysf.ysfreflectordb.id, 10000u + id % 90000u);

	def(g_Keys.files.pid, "/var/run/xlxd.pid");
	def(g_Keys.files.white, dir + "urfd.whitelist");
	def(g_Keys.files.black, dir + "urfd.blacklist");
	def(g_Keys.files.interlink, dir + "urfd.interlink");
	def(g_Keys.files.terminal, dir + "urfd.terminal");

	const std::tuple<const SJsonKeys::DB &, const char *, const char *, unsigned> dbs[] = {
		{ g_Keys.dmriddb, "dmrid.dat", "https://radioid.net/static/user.csv, http://www.pistar.uk/downloads/DMRIds.dat, http://xlxapi.rlx.lu/api/exportdmr.php", 179u },
		{ g_Keys.nxdniddb, "nxdn.dat", "https://radioid.net/static/nxdn.csv", 1440u },
		{ g_Keys.ysftxrxdb, "ysfnode.dat", "http://xlxapi.rlx.lu/api/exportysfrepeaters.php", 191u } };
	for (const auto &[db, file, url, refresh] : dbs)
	{
		def(db.mode, "both");
		// with Mode = http and no FilePath there is no cache, as said
		if (ERefreshType::http != GetRefreshType(db.mode))
			def(db.filepath, dir + file);
		// a file alone needs neither
		if (ERefreshType::file != GetRefreshType(db.mode))
		{
			def(db.url, url);
			def(db.refreshmin, refresh);
		}
	}
}

// two listeners on one port: with SO_REUSEADDR both start, and one of them gets nothing
void CConfigure::checkPorts() const
{
	std::map<std::pair<bool, unsigned>, std::string> used;	// TCP or UDP, port: whose
	auto add = [&](bool tcp, const std::string &name, const std::string &enable, const std::string &port, bool standard) {
		const bool on = data.contains(enable) && data[enable].is_boolean() ? data[enable].get<bool>() : standard;
		const unsigned p = on && data.contains(port) && data[port].is_number_unsigned() ? data[port].get<unsigned>() : 0;
		if (!p)
			return;
		const auto first = used.emplace(std::make_pair(tcp, p), name);
		if (!first.second)
			std::cout << "WARNING: [" << name << "] and [" << first.first->second << "] have the same " << (tcp ? "TCP" : "UDP") << " port " << p << ", one of them will not work" << std::endl;
	};
	const auto &k = g_Keys;
	add(false, JDCS, k.dcs.enable, k.dcs.port, true);
	add(false, JDEXTRA, k.dextra.enable, k.dextra.port, true);
	add(false, JDPLUS, k.dplus.enable, k.dplus.port, true);
	add(false, JDMRPLUS, k.dmrplus.enable, k.dmrplus.port, true);
	add(false, JM17, k.m17.enable, k.m17.port, true);
	add(false, JYSF, k.ysf.enable, k.ysf.port, true);
	add(false, JURF, k.urf.enable, k.urf.port, true);
	add(false, JNXDN, k.nxdn.enable, k.nxdn.port, false);
	add(false, JP25, k.p25.enable, k.p25.port, false);
	add(false, JXLXPEER, k.xlxpeer.enable, k.xlxpeer.port, false);
	add(false, JMMDVM, k.mmdvm.enable, k.mmdvm.port, false);
	add(false, JUSRP, k.usrp.enable, k.usrp.rxport, false);
	add(false, JOPENBRIDGE, k.openbridge.enable, k.openbridge.localport, false);
	add(false, JSVXSERVER, k.svxs.enable, k.svxs.port, false);
	add(true, JTRANSCODER, "", k.tc.port, true);
	add(true, JSVXSERVER, k.svxs.enable, k.svxs.port, false);
	add(true, "Admin", k.admin.enable, k.admin.port, false);
	add(true, JWEBSOCKET, k.ws.enable, k.ws.port, true);
	for (unsigned n = 1; n <= MMDVMCLI_MAX_INSTANCES; n++)
	{
		const auto ck = MmdvmClientKeys(n);
		add(false, data.contains(MmdvmClientNameKey(n)) ? data[MmdvmClientNameKey(n)].get<std::string>() : MmdvmClientDefaultName(n), ck.enable, ck.localport, false);
	}
}

// the password of the examples, which everybody knows
void CConfigure::checkPasswords() const
{
	auto example = [this](const std::string &key) { return data.contains(key) && data[key].is_string() && 0 == data[key].get<std::string>().compare("changeme"); };
	auto on = [this](const std::string &key) { return data.contains(key) && data[key].is_boolean() && data[key].get<bool>(); };
	auto warn = [](const std::string &what) { std::cout << "WARNING: " << what << " is still changeme from the example, everybody knows it: set one of your own" << std::endl; };
	const auto &k = g_Keys;
	if (on(k.admin.enable) && example(k.admin.password))
		warn("[Admin] Password");
	if (on(k.svx.enable) && example(k.svx.password))
		warn(std::string("[") + JSVXREFLECTOR + "] Password");
	if (on(k.openbridge.enable) && example(k.openbridge.passphrase))
		warn(std::string("[") + JOPENBRIDGE + "] Passphrase");
	for (unsigned n = 1; n <= MMDVMCLI_MAX_INSTANCES; n++)
	{
		const auto ck = MmdvmClientKeys(n);
		if (on(ck.enable) && example(ck.password))
			warn("[" + (data.contains(MmdvmClientNameKey(n)) ? data[MmdvmClientNameKey(n)].get<std::string>() : MmdvmClientDefaultName(n)) + "] Password");
	}
	const std::tuple<const std::string &, const char *, const char *> users[] = { { k.mmdvm.enable, "mmdvmUsr_", JMMDVM }, { k.svxs.enable, "svxsUser_", JSVXSERVER } };
	for (const auto &[enable, prefix, section] : users)
	{
		const std::string p(prefix);
		if (on(enable))
			for (auto it = data.begin(); it != data.end(); ++it)
				if (0 == it.key().compare(0, p.size(), p) && example(it.key()))
					warn(std::string("[") + section + "] the password of " + it.key().substr(p.size()));
	}
}

bool CConfigure::isDefined(ErrorLevel level, const std::string &section, const std::string &pname, const std::string &key, bool &rval)
{
	if (data.contains(key))
		return true;

	if (ErrorLevel::mild == level)
	{
		std::cout << "WARNING: [" << section << ']' << pname << " is not defined" << std::endl;
		data[key] = nullptr;
	}
	else
	{
		std::cerr << "ERROR: [" << section << ']' << pname << " is not defined" << std::endl;
		rval = true;
	}
	return false;
}

void CConfigure::checkAutoLink(const std::string &section, const std::string &pname, const std::string &key, bool &rval) const
{
	const auto autolinkModule = GetAutolinkModule(key);
	if (' ' != autolinkModule)
	{
		auto ismods = data.contains(g_Keys.modules.modules);
		const auto mods(ismods ? data[g_Keys.modules.modules].get<std::string>() : "");
		if (std::string::npos == mods.find(autolinkModule))
		{
			std::cerr << "ERROR: [" << section << ']' << pname << " module '" << autolinkModule << "' not a configured module" << std::endl;
			rval = true;
		}
	}
}

std::string CConfigure::getDataRefreshType(ERefreshType type) const
{
	if (ERefreshType::both == type)
		return std::string("both");
	else if (ERefreshType::file == type)
		return std::string("file");
	else
		return std::string("http");
}

unsigned CConfigure::getUnsigned(const std::string &valuestr, const std::string &label, unsigned min, unsigned max, unsigned def) const
{
	return ParseUnsigned(valuestr, "line #" + std::to_string(counter) + ": " + label, min, max, def);
}

unsigned CConfigure::ParseUnsigned(const std::string &value, const std::string &label, unsigned min, unsigned max, unsigned def)
{
	unsigned long i = def;
	try
	{
		size_t used = 0;
		if (value.empty() || !isdigit((unsigned char)value[0]))	// stoul takes " 12" and "-1" (as a huge number)
			throw std::invalid_argument(value);
		i = std::stoul(value, &used);
		if (used != value.size())
			throw std::invalid_argument(value);
	}
	catch (const std::exception &)
	{
		std::cout << "WARNING: " << label << " '" << value << "' is no number. Set to " << def << std::endl;
		return def;
	}
	if (i < min || i > max)
	{
		std::cout << "WARNING: " << label << " is out of range. Reset to " << def << std::endl;
		return def;
	}
	return unsigned(i);
}

bool CConfigure::getBool(const std::string &value, const std::string &key) const
{
	bool known;
	const bool on = IniBool(value, &known);
	if (!known)
		std::cout << "WARNING: line #" << counter << ": " << key << (value.empty() ? " has no value" : " = " + value + " is neither true nor false") << ", taken as false" << std::endl;
	else if (on && !strchr("tT1", value[0]))
		std::cout << "NOTE: line #" << counter << ": " << key << " = " << value << " is taken as true" << std::endl;
	return on;
}

// the value of a TG line, <module>[,TS1|TS2], without spaces and in capitals
std::string CConfigure::getTGModule(const std::string &value, const std::string &key) const
{
	std::string v;
	for (unsigned char c : value)
		if (!std::isspace(c))
			v += char(std::toupper(c));
	if (v.size() > 1 && v.compare(1, std::string::npos, ",TS1") && v.compare(1, std::string::npos, ",TS2"))
		std::cout << "WARNING: line #" << counter << ": " << key << " = " << value << ": after the module only TS1 or TS2 is known, as in " << v[0] << ",TS2" << std::endl;
	return v;
}

std::string CConfigure::getGain(const std::string &value, const std::string &label) const
{
	// a gain in dB as a string, the protocols read it with stoi
	char *end = nullptr;
	errno = 0;
	const long db = strtol(value.c_str(), &end, 10);
	if (value.empty() || isspace((unsigned char)value[0]) || *end || errno)
	{
		std::cout << "WARNING: line #" << counter << ": " << label << " '" << value << "' is no number. Set to 0" << std::endl;
		return "0";
	}
	if (db < -40 || db > 40)
	{
		std::cout << "WARNING: line #" << counter << ": " << label << " is out of range (-40 to 40). Limit to " << std::clamp(db, -40L, 40L) << std::endl;
		return std::to_string(std::clamp(db, -40L, 40L));
	}
	return value;
}

bool CConfigure::isDecimal(const std::string &value, const std::string &label) const
{
	char *end = nullptr;
	const double d = strtod(value.c_str(), &end);
	if (value.empty() || isspace((unsigned char)value[0]) || *end || !std::isfinite(d))
	{
		std::cout << "WARNING: line #" << counter << ": " << label << " '" << value << "' is no number, ignored" << std::endl;
		return false;
	}
	return true;
}

// [APRS] Sources: YSF and M17, comma separated, any case; true when another name is in it
bool CConfigure::aprsSources(const std::string &value, std::string &list) const
{
	std::vector<std::string> names;
	split(value, ',', names);
	bool bad = false;
	bool ysf = false, m17 = false;
	for (auto n : names)
	{
		trim(n);
		for (auto &c : n) c = char(std::toupper((unsigned char)c));
		if (n == "YSF")
			ysf = true;
		else if (n == "M17")
			m17 = true;
		else if (!n.empty())
		{
			std::cerr << "ERROR: line #" << counter << ": [" << JAPRS << "] Sources: " << n << " is not a source to switch on, only YSF and M17 are (D-Star and DMR always report)" << std::endl;
			bad = true;
		}
	}
	list = std::string(ysf ? "YSF" : "") + (ysf && m17 ? "," : "") + (m17 ? "M17" : "");
	return bad;
}

void CConfigure::checkAprs(bool &rval)
{
	const auto &k = g_Keys.aprs;
	if (!data.contains(k.enable))
		data[k.enable] = false;
	const std::string mods = data.contains(g_Keys.modules.modules) && data[g_Keys.modules.modules].is_string() ? data[g_Keys.modules.modules].get<std::string>() : std::string();
	// the keys of a module urfd does not have
	for (char m = 'A'; m <= 'Z'; m++)
	{
		for (const auto &key : { AprsSourcesKeyOf(m), AprsPrecisionKeyOf(m) })
		{
			if (data.contains(key) && std::string::npos == mods.find(m))
			{
				std::cout << "WARNING: [" << JAPRS << "] " << key.substr(4) << " is for an unconfigured module. Deleting..." << std::endl;
				data.erase(key);
			}
		}
	}
	const std::pair<const std::string &, nlohmann::json> defaults[] = {
		{ k.server, "rotate.aprs2.net:14580" }, { k.modules, "" }, { k.sources, "" }, { k.precision, 3u }, { k.ssid, 10u },
		{ k.numbers, "" }, { k.standard, true }, { k.interval, 300u }, { k.ids, "" } };	// unsigned, for GetUnsigned()
	for (const auto &[key, def] : defaults)
	{
		if (!data.contains(key))
			data[key] = def;
	}
	if (!data[k.enable].get<bool>())
		return;

	if (isDefined(ErrorLevel::fatal, JAPRS, JCALLSIGN, k.callsign, rval))
	{
		// the login and the object's source: an APRS-IS callsign, with an SSID 0 to 15 or without,
		// at most 9 characters in all
		static const std::regex login("^[A-Z0-9]{1,9}(-([0-9]|1[0-5]))?$", std::regex::extended);
		const std::string callsign = data[k.callsign].get<std::string>();
		if (callsign.size() > 9 || !std::regex_match(callsign, login))
		{
			std::cerr << "ERROR: [" << JAPRS << "] Callsign '" << data[k.callsign].get<std::string>() << "' is no APRS callsign" << std::endl;
			rval = true;
		}
	}
	isDefined(ErrorLevel::fatal, JAPRS, "Passcode", k.passcode, rval);
	std::string host;
	uint16_t port = 0;
	if (!SplitAprsServer(data[k.server].get<std::string>(), host, port))
	{
		std::cerr << "ERROR: [" << JAPRS << "] Server '" << data[k.server].get<std::string>() << "' is not host:port" << std::endl;
		rval = true;
	}

	// the modules that report: configured ones only
	std::string kept;
	for (char m : data[k.modules].get<std::string>())
	{
		if (std::string::npos == mods.find(m))
			std::cout << "WARNING: [" << JAPRS << "] Modules: " << m << " is no configured module, ignored" << std::endl;
		else
			kept += m;
	}
	data[k.modules] = kept;
	if (kept.empty() && data[k.numbers].get<std::string>().empty())
		std::cout << "WARNING: [" << JAPRS << "] neither Modules nor Numbers is set: no position is reported" << std::endl;

	// the reflector as an object: with both coordinates only
	const bool hasLat = data.contains(k.latitude), hasLon = data.contains(k.longitude);
	if (hasLat != hasLon)
	{
		std::cout << "WARNING: [" << JAPRS << "] Latitude and Longitude go together, the reflector is not sent as an object" << std::endl;
		data.erase(k.latitude);
		data.erase(k.longitude);
	}
}

std::set<uint32_t> CConfigure::talkgroups(void) const
{
	std::set<uint32_t> tgs;
	for (char m = 'A'; m <= 'Z'; m++)
		if (data.contains(ModuleTGKey(m)))
			tgs.insert(data[ModuleTGKey(m)].get<unsigned>());
	std::vector<std::string> prefixes = { "mmdvmTG", "obpTG" };
	for (unsigned n = 1; n <= MMDVMCLI_MAX_INSTANCES; n++)
		prefixes.push_back(MmdvmClientPrefix(n) + "TG");
	for (const auto &[key, value] : data.items())
		for (const auto &p : prefixes)
			if (key.size() > p.size() && key.size() <= p.size() + 8 && 0 == key.compare(0, p.size(), p) && std::all_of(key.begin() + p.size(), key.end(), [](unsigned char c) { return std::isdigit(c); }))
				tgs.insert(uint32_t(std::stoul(key.substr(p.size()))));
	return tgs;
}

void CConfigure::checkAprsNumbers(bool &rval)
{
	const bool on = data[g_Keys.aprs.enable].get<bool>();
	std::map<uint32_t, std::string> services;
	for (const auto &[id, section] : data[g_Keys.service.sections].items())
	{
		SService service;
		ServiceRemarks errors, warnings;
		ParseService(id, section.get<ServiceKeys>(), GetString(g_Keys.modules.modules), service, errors, warnings);
		for (const uint32_t n : service.numbers)
			services[n] = id;
		if (service.position && !on)
			std::cout << "NOTE: [Service." << id << "] Allow = position: without [" << JAPRS << "] Enable = true it gets none" << std::endl;
	}
	ServiceRemarks errors;
	const auto numbers = ParseNumbers(data[g_Keys.aprs.numbers].get<std::string>(), errors);
	if (!on || numbers.empty())
		return;

	const std::string where = std::string("[") + JAPRS + "] Numbers";
	const auto tgs = talkgroups();
	const auto bad = [&](const std::string &text)
	{
		std::cerr << "ERROR: " << where << text << std::endl;
		rval = true;
	};
	if (!GetBoolean(g_Keys.priv.enable))
		bad(std::string(" needs [") + JPRIVATE + "] Enable = true");
	else if (!GetBoolean(g_Keys.priv.messages))
		std::cout << "WARNING: " << where << " does nothing with [" << JPRIVATE << "] Messages = false" << std::endl;
	for (const uint32_t n : numbers)
	{
		const std::string number = std::to_string(n);
		if (tgs.count(n))
			bad(": " + number + " is a mapped talkgroup");
		if (services.count(n))
			bad(": " + number + " belongs to [Service." + services[n] + "]");
		// one line for all: the connections take the list of [MMDVMClient]
		std::string sections;
		const auto listed = [&](const std::string &section, const std::string &enable, const std::string &ids)
		{
			if (!data.contains(enable) || !GetBoolean(enable) || !data.contains(ids))
				return;
			CPrivateIds list;
			list.Set(data[ids].get<std::string>());
			if (list.Match(n))
				sections += (sections.empty() ? "[" : ", [") + section + "]";
		};
		for (unsigned i = 1; i <= MMDVMCLI_MAX_INSTANCES; i++)
			listed(data.contains(MmdvmClientNameKey(i)) ? data[MmdvmClientNameKey(i)].get<std::string>() : MmdvmClientDefaultName(i), MmdvmClientKeys(i).enable, MmdvmClientKeys(i).privateids);
		listed(JOPENBRIDGE, g_Keys.openbridge.enable, g_Keys.openbridge.privateids);
		if (!sections.empty())
			std::cout << "NOTE: " << where << ": " << number << " is in PrivateIds of " << sections << " as well: urfd takes the positions itself, only texts that are no APRS command still go there" << std::endl;
	}
}

unsigned CConfigure::GetModuleMaxTx(char module) const
{
	if (IsPrivateCode(module))
		return GetUnsigned(g_Keys.priv.maxtx);
	if (Contains(ModuleMaxTxKeyOf(module)))
		return GetUnsigned(ModuleMaxTxKeyOf(module));
	return Contains(ModuleMaxTxKey) ? GetUnsigned(ModuleMaxTxKey) : 0;
}

void CConfigure::checkPrivate()
{
	const auto &k = g_Keys.priv;
	const std::pair<const std::string &, nlohmann::json> defaults[] = {
		{ k.enable, false }, { k.channels, 8u }, { k.maxtx, 0u }, { k.locationtimeout, 1440u }, { k.replytimeout, 10u }, { k.messages, true }, { k.messageformat, "motorola" }, { k.translatemessages, true }, { k.formats, nlohmann::json::object() } };	// unsigned, for GetUnsigned()
	for (const auto &[key, def] : defaults)
	{
		if (!data.contains(key))
			data[key] = def;
	}
}

void CConfigure::checkAccess(const std::map<unsigned, std::pair<unsigned, std::string>> &rules, bool &rval)
{
	const auto &k = g_Keys.access;
	const auto &c = g_Keys.cred;	// has its own defaults by now
	const std::pair<const std::string &, nlohmann::json> defaults[] = { { k.enable, false }, { k.backend, "ini" }, { k.fallback, "allow" },
		{ k.path, data[c.path] }, { k.host, data[c.host] }, { k.port, data[c.port] }, { k.database, data[c.database] }, { k.user, data[c.user] },
		{ k.password, data[c.password] }, { k.timeout, data[c.timeout] }, { k.table, "urfd_access" }, { k.refresh, 60u },
		{ k.service, "" }, { k.asktimeout, 1000u }, { k.ontimeout, "last" },
		{ k.logindays, 30u }, { k.loginnet, "ipv6/64" } };	// unsigned, for GetUnsigned()
	for (const auto &[key, def] : defaults)
	{
		if (!data.contains(key))
			data[key] = def;
	}
	CheckDatabase(JACCESS, GetString(k.backend), GetString(k.table), rval);
	checkProgram(JACCESS, k.service, "access", "api" == GetString(k.backend), rval);
	std::string list;
	for (const auto &[number, line] : rules)
	{
		const std::string where = "line #" + std::to_string(line.first) + ": [" + JACCESS + "] Rule" + std::to_string(number) + ": ";
		SAccessRule rule;
		std::string err;
		const bool parsed = ParseAccessRule(line.second, rule, err);
		if (parsed && GetString(k.service).empty() && (EAccess::ask == rule.listen || EAccess::ask == rule.talk))
			err = "ask needs Service";
		else if (parsed && rule.mode != "*")
			for (const auto &name : SplitProtocolList(rule.mode))
			{
				if (EProtocol::none != FindProtocolName(name))
					continue;
				// inicheck loads no plugin
				if (PluginHook)
					err = "unknown protocol " + name;
				else
					std::cout << "NOTE: " << where << name << " is no protocol of urfd, perhaps one of a plugin: not checked here" << std::endl;
			}
		if (!err.empty())
		{
			std::cerr << "ERROR: " << where << err << std::endl;
			rval = true;
			continue;
		}
		list += line.second + '\n';
	}
	data[k.rules] = list;
}

void CConfigure::checkProgram(const std::string &section, const std::string &key, const std::string &right, bool needed, bool &rval)
{
	const std::string id = GetString(key);
	// ask in a rule needs no Backend = api, it may be in the database
	const bool used = needed || (right == "access" && !id.empty());
	std::string err;
	if (id.empty() && needed)
		err = "Backend = api needs Service";
	else if (!id.empty() && !data[g_Keys.service.sections].contains(id))
		err = "Service = " + id + ": there is no [Service." + id + "]";
	for (const auto &[sid, keys] : data[g_Keys.service.sections].items())
	{
		SService service;
		ServiceRemarks errors, warnings;
		ParseService(sid, keys.get<ServiceKeys>(), "", service, errors, warnings);
		const auto rights = service.Allow();
		const bool has = rights.end() != std::find(rights.begin(), rights.end(), right);
		if (sid == id && !has)
			err = "Service = " + id + ": [Service." + id + "] needs Allow = " + right;
		else if (has && !used)
			std::cout << "WARNING: [Service." << sid << "] Allow = " << right << " does nothing without " << (right == "credentials" ? "Backend = api and " : "")
			          << "Service = " << sid << " in [" << section << ']' << std::endl;
	}
	if (!err.empty())
	{
		std::cerr << "ERROR: [" << section << "] " << err << std::endl;
		rval = true;
	}
}

void CConfigure::checkServices(const std::map<std::string, SServiceSection> &sections, bool &rval)
{
	const std::string mods = data.contains(g_Keys.modules.modules) && data[g_Keys.modules.modules].is_string() ? data[g_Keys.modules.modules].get<std::string>() : std::string();
	const auto tgs = talkgroups();
	nlohmann::json list = nlohmann::json::object();
	std::map<uint32_t, std::string> numbers;		// whose they are
	std::map<std::string, std::string> names, rights;
	for (const auto &[id, section] : sections)
	{
		SService service;
		ServiceRemarks errors, warnings;
		ParseService(id, section.keys, mods, service, errors, warnings);
		const auto once = [&, &sid = id](auto &owners, const auto &what, const char *key, const std::string &text) {
			const auto [it, first] = owners.emplace(what, sid);
			if (!first)
				errors.emplace_back(key, text + " [Service." + it->second + "] already");
		};
		for (const uint32_t n : service.numbers)
		{
			if (tgs.count(n))
				errors.emplace_back("Numbers", "Numbers: " + std::to_string(n) + " is a mapped talkgroup");
			once(numbers, n, "Numbers", "Numbers: " + std::to_string(n) + " belongs to");
		}
		if (!service.name.empty())
			once(names, service.name, "Name", "Name: " + service.name + " belongs to");
		if (service.access)
			once(rights, std::string("access"), "Allow", "Allow: only one service has access,");
		if (service.credentials)
			once(rights, std::string("credentials"), "Allow", "Allow: only one service has credentials,");
		if ((service.text || service.voice) && !GetBoolean(g_Keys.priv.enable))
			errors.emplace_back("Allow", std::string("Allow: text and voice need [") + JPRIVATE + "] Enable = true");
		// as for [USRP]: the audio is what tcd makes of a transmission
		const std::string transcoded = GetUnsigned(g_Keys.tc.port) ? GetString(g_Keys.tc.modules) : std::string();
		if (service.announce || service.listen)
			for (const char m : service.modules)
			{
				if (std::string::npos == mods.find(m))
					continue;	// it is among the errors
				if (std::string::npos == transcoded.find(m))
					errors.emplace_back("Modules", std::string("Modules: ") + m + " is not a transcoded module");
				if (data.contains(ModuleProtocolsKey(m)))
				{
					const auto open = SplitProtocolList(GetString(ModuleProtocolsKey(m)));
					if (open.end() == std::find(open.begin(), open.end(), "Service"))
						errors.emplace_back("Modules", std::string("Modules: ") + m + " is closed to Service ([" + JMODULES + "] Protocols" + m + ")");
				}
			}
		if (!GetBoolean(g_Keys.ws.enable))
			errors.emplace_back("", std::string("needs [") + JWEBSOCKET + "] Enable = true");

		const auto where = [&, &sid = id, &sec = section](const std::string &key) {
			const auto it = sec.lines.find(key);
			return "line #" + std::to_string(it != sec.lines.end() ? it->second : sec.line) + ": [Service." + sid + "] ";
		};
		for (const auto &[key, text] : warnings)
			std::cout << "WARNING: " << where(key) << text << std::endl;
		for (const auto &[key, text] : errors)
		{
			std::cerr << "ERROR: " << where(key) << text << std::endl;
			rval = true;
		}
		list[id] = section.keys;
	}
	data[g_Keys.service.sections] = list;
}

// "host:port", "[v6]:port": true when it is one
bool CConfigure::SplitAprsServer(const std::string &server, std::string &host, uint16_t &port)
{
	const auto colon = server.rfind(':');
	if (std::string::npos == colon || 0 == colon || colon + 1 >= server.size())
		return false;
	host = server.substr(0, colon);
	if ('[' == host.front())
	{
		if (host.size() < 3 || ']' != host.back())
			return false;
		host = host.substr(1, host.size() - 2);
	}
	else if (std::string::npos != host.find(':'))
		return false;	// IPv6 needs its brackets
	const std::string p = server.substr(colon + 1);
	if (p.size() > 5 || !std::all_of(p.begin(), p.end(), [](unsigned char c) { return std::isdigit(c); }))
		return false;
	const unsigned long n = std::stoul(p);
	if (0 == n || n > 65535)
		return false;
	port = uint16_t(n);
	return std::none_of(host.begin(), host.end(), [](char c) { return std::isspace((unsigned char)c) || std::iscntrl((unsigned char)c); });
}

void CConfigure::badParam(const std::string &key) const
{
	std::cout << "WARNING: line #" << counter << ": Unexpected parameter: '" << key << "'" << std::endl;
}

bool CConfigure::checkModules(std::string &m) const
{
	for (unsigned i=0; i<m.size(); i++)
		if (islower(m[i]))
			m[i] = toupper(m[i]);

	const std::string all("ABCDEFGHIJKLMNOPQRSTUVWXYZ");
	std::string found;
	for (auto c : all)
		if (std::string::npos != m.find(c) && std::string::npos == found.find(c))
			found.append(1, c);
	m.assign(found);
	return m.empty();
}

void CConfigure::setAutolink(const std::string &section, const std::string &key, const std::string &value)
{
	if (value.empty())
		return;	// no module, as without the line
	auto c = toupper((unsigned char)value[0]);
	if (isupper(c))
		data[key] = std::string(1, c);
	else
		std::cout << "WARNING: line #" << counter << ": " << section << " AutoLinkModule is invalid: '" << value.substr(0, 1) << "'" << std::endl;
}

void CConfigure::checkFile(const std::string &section, const std::string &key, const std::string &filepath) const
{
	struct stat sstat;
	auto rval = stat(filepath.c_str(), &sstat);
	if (rval)
	{
		std::cout << "WARNING: [" << section << ']' << key << " \"" << filepath << "\": " << strerror(errno) << std::endl;
	}
}

#ifdef INICHECK
// without the DHT a reflector line with only modules has no address to link to
void CConfigure::checkInterlinkWithoutDht(const std::string &filepath) const
{
	// as CInterlinkMap reads it: callsign, then address and modules, or the modules alone;
	// its own callsigns (the reflector's, the [M17] one) it skips as self links
	const std::string own(GetString(g_Keys.names.callsign));
	const std::string ownM17(Contains(g_Keys.m17.callsign) ? GetString(g_Keys.m17.callsign) : std::string());
	std::ifstream file(filepath);
	std::string line;
	while (std::getline(file, line))
	{
		std::istringstream tokens(line);
		std::string cs, second, third;
		if (!(tokens >> cs) || '#' == cs[0] || !(tokens >> second) || (tokens >> third))
			continue;
		std::transform(cs.begin(), cs.end(), cs.begin(), ::toupper);
		if (8 == cs.size() && 0 == cs.compare(0, 4, "M17-") && 'L' == cs[7])
			cs.resize(7);	// mrefd's mark of a legacy reflector
		if (cs == own || (!ownM17.empty() && cs == ownM17))
			continue;
		std::cout << "WARNING: [" << JFILES << ']' << JINTERLINKPATH << ": " << cs << " has no address and needs the DHT, which is off: the line is skipped" << std::endl;
	}
}
#endif

void CConfigure::Dump(bool justpublic) const
{
	std::shared_lock<std::shared_mutex> lock(m_Lock);
	nlohmann::json tmpjson = data;
	if (tmpjson.contains(g_Keys.service.sections))
		for (auto &service : tmpjson[g_Keys.service.sections])
			service.erase("Token");
	if (justpublic)
	{
		for (auto &it : data.items())
		{
			if (islower(it.key().at(0)))
				tmpjson.erase(it.key());
		}
	}
	std::cout << tmpjson.dump(4) << std::endl;
}

ERefreshType CConfigure::GetRefreshType(const std::string &key) const
{
	std::shared_lock<std::shared_mutex> lock(m_Lock);
	ERefreshType type = ERefreshType::http;
	if (data.contains(key))
	{
		if (data[key].is_string())
		{
			auto s = data[key].get<std::string>();
			if (0 == s.compare("both"))
				type = ERefreshType::both;
			else if (0 == s.compare("file"))
				type = ERefreshType::file;
			else
				type = ERefreshType::http;
		}
	}
	return type;
}

bool CConfigure::Contains(const std::string &key) const
{
	std::shared_lock<std::shared_mutex> lock(m_Lock);
	return data.contains(key);
}

std::string CConfigure::GetString(const std::string &key) const
{
	std::shared_lock<std::shared_mutex> lock(m_Lock);
	std::string str;
	if (data.contains(key))
	{
		if (data[key].is_null())
		{
			// null is the same thing as an empty string
			return str;
		}
		else if (data[key].is_string())
		{
			str.assign(data[key].get<std::string>());
		}
		else
			std::cerr << "ERROR: GetString(): '" << key << "' is not a string" << std::endl;
	}
	else
	{
		std::cerr << "ERROR: GetString(): item at '" << key << "' is not defined" << std::endl;
	}
	return str;
}

unsigned CConfigure::GetUnsigned(const std::string &key) const
{
	std::shared_lock<std::shared_mutex> lock(m_Lock);
	unsigned u = 0;
	if (data.contains(key))
	{
		if (data[key].is_number_unsigned())
		{
			u = data[key].get<unsigned>();
		}
		else
			std::cerr << "ERROR: GetUnsigned(): '" << key << "' is not an unsigned value" << std::endl;
	}
	else
	{
		std::cerr << "ERROR: GetUnsigned(): item at '" << key << "' is not defined" << std::endl;
	}
	return u;
}

bool CConfigure::GetBoolean(const std::string &key) const
{
	std::shared_lock<std::shared_mutex> lock(m_Lock);
	if (data.contains(key) && data[key].is_boolean())
		return data[key].get<bool>();
	else
		return false;
}

char CConfigure::GetAutolinkModule(const std::string &key) const
{
	std::shared_lock<std::shared_mutex> lock(m_Lock);
	char c = ' ';
	if (data.contains(key))
	{
		if (data[key].is_string())
		{
			c = data[key].get<std::string>().at(0);
		}
	}
	return c;
}

bool CConfigure::IsString(const std::string &key) const
{
	std::shared_lock<std::shared_mutex> lock(m_Lock);
	if (data.contains(key))
		return data[key].is_string();
	return false;
}

#ifdef INICHECK
SJsonKeys g_Keys;
int main(int argc, char *argv[])
{
	if (3 == argc && strlen(argv[1]) > 1 && '-' == argv[1][0])
	{
		CConfigure d;
		auto rval = d.ReadData(argv[2]);
		if ('q' != argv[1][1])
			d.Dump(('n' == argv[1][1]) ? true : false);
		return rval ? EXIT_FAILURE : EXIT_SUCCESS;
	}
	std::cerr << "Usage: " << argv[0] << " -(q|n|v) FILENAME\nWhere:\n\t-q just prints warnings and errors.\n\t-n also prints keys that begin with an uppercase letter.\n\t-v prints all keys, warnings and errors." << std::endl;
	return EXIT_SUCCESS;
}
#endif
