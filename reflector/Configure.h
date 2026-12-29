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

#pragma once

#include <cstdint>
#include <string>
#include <regex>
#include <map>
#include <set>
#include <vector>
#include <utility>
#include <functional>
#include <mutex>
#include <shared_mutex>
#include <nlohmann/json.hpp>
#include "JsonKeys.h"
#include "PrivateCode.h"
#include "ServiceMessage.h"

enum class ErrorLevel { fatal, mild };
enum class ERefreshType { file, http, both };
enum class ESection { none, names, ip, modules, urf, dplus, dextra, dcs, g3, dmrplus, mmdvm, nxdn, bm, ysf, p25, m17, usrp, dmrid, nxdnid, ysffreq, files, tc, mmdvmclient, echo, svx, svxserver, plugins, extra, admin, dcsclient, ysfclient, dextraclient, dplusclient, callinghome, websocket, dashboard, credentials, openbridge, dht, aprs, priv, access, service };

// the lines of an ini section in the order of the file: key, value
using CIniSection = std::vector<std::pair<std::string, std::string>>;
// the sections ReadData does not know, by name
using CIniSections = std::map<std::string, CIniSection>;

// for the plugins, which read their switches with it; urfd itself uses getBool
#define IS_TRUE(a) ((a)=='t' || (a)=='T' || (a)=='1')

class CConfigure
{
public:
	// a module's talkgroup ([Modules] TG<M> = <number>), 0 for none
	unsigned GetModuleTG(char module) const { return Contains(ModuleTGKey(module)) ? GetUnsigned(ModuleTGKey(module)) : 0; }
	// [Modules] MaxTx<M>, else MaxTx: seconds a transmission on the module may last, 0 = no limit;
	// for a private channel [Private] MaxTx
	unsigned GetModuleMaxTx(char module) const;
	CConfigure();
	// fills this object from the ini; not while other threads read it: a reload
	// reads into a new CConfigure and hands its data over with SetData
	bool ReadData(const std::string &path);
	bool Contains(const std::string &key) const;
	void Dump(bool justpublic) const;
	std::string GetString(const std::string &key) const;
	unsigned GetUnsigned(const std::string &key) const;
	bool GetBoolean(const std::string &key) const;
	ERefreshType GetRefreshType(const std::string &key) const;
	bool IsString(const std::string &key) const;
	char GetAutolinkModule(const std::string &key) const;
	// the data itself, for the thread that reads or reloads the configuration
	// (protocol initialization, reload); other threads use GetDataCopy
	const nlohmann::json &GetData() { return data; }
	nlohmann::json GetDataCopy() const { std::shared_lock<std::shared_mutex> lock(m_Lock); return data; }
	const std::string &GetPath() const { return inipath; }	// the ini last read
	void SetData(const nlohmann::json &d) { std::unique_lock<std::shared_mutex> lock(m_Lock); data = d; }

	// for the plugins (Plugin.h): ReadData hands them the sections it does not
	// know at its end; true on an error. Not set in inicheck and dbutil.
	static std::function<bool(CConfigure &, const CIniSections &)> PluginHook;
	// the external address the running reflector knows (v6 true: IPv6), so a reload
	// takes it instead of asking the services again; unset at start
	static std::function<std::string(bool v6)> KnownExternalIp;
	// a plugin's settings, under keys of its own
	void Set(const std::string &key, const nlohmann::json &value) { std::unique_lock<std::shared_mutex> lock(m_Lock); data[key] = value; }
	// a plugin's number from min to max, def when it is out of range or no number (with a warning on label)
	static unsigned ParseUnsigned(const std::string &value, const std::string &label, unsigned min, unsigned max, unsigned def);
	// [APRS] Server: "host:port" or "[IPv6]:port"; false when it is neither
	static bool SplitAprsServer(const std::string &server, std::string &host, uint16_t &port);

private:
	// CFGDATA data;
	unsigned counter;
	nlohmann::json data;
	mutable std::shared_mutex m_Lock;	// the getters against SetData of a reload
	std::string inipath;
	std::regex IPv4RegEx, IPv6RegEx;

	std::string getDataRefreshType(ERefreshType t) const;
	unsigned getUnsigned(const std::string &value, const std::string &label, unsigned min, unsigned max, unsigned defaultvalue) const;
	std::string getGain(const std::string &value, const std::string &label) const;
	bool getBool(const std::string &value, const std::string &key) const;	// a warning on anything but true and false, the key in it
	std::string getTGModule(const std::string &value, const std::string &key) const;
	void setDefaults(const std::map<std::string, std::map<std::string, unsigned>> &keys, bool namedClients);	// keys: of each section, with their lines
	void checkPorts() const;
	void checkPasswords() const;
	bool isDecimal(const std::string &value, const std::string &label) const;
	void badParam(const std::string &param) const;
	bool checkModules(std::string &m) const;
	bool aprsSources(const std::string &value, std::string &list) const;
	void checkAprs(bool &rval);
	void checkAprsNumbers(bool &rval);	// after everything else: Numbers against what others have
	std::set<uint32_t> talkgroups(void) const;	// the DMR talkgroups: of the modules, and the TG lines
	void checkPrivate();
	void checkAccess(const std::map<unsigned, std::pair<unsigned, std::string>> &rules, bool &rval);	// number: line, text
	// [Access] and [Credentials], after checkServices: the program that key (Service) names
	void checkProgram(const std::string &section, const std::string &key, const std::string &right, bool needed, bool &rval);
	// a [Service.<id>] section: its line, its keys and the line of each
	struct SServiceSection { unsigned line; ServiceKeys keys; std::map<std::string, unsigned> lines; };
	void checkServices(const std::map<std::string, SServiceSection> &sections, bool &rval);	// by id
	void checkFile(const std::string &section, const std::string &key, const std::string &filepath) const;
#ifdef INICHECK
	void checkInterlinkWithoutDht(const std::string &filepath) const;
#endif
	void setAutolink(const std::string &section, const std::string &key, const std::string &value);
	bool isDefined(ErrorLevel level, const std::string &section, const std::string &pname, const std::string &key, bool &rval);
	void checkAutoLink(const std::string &section, const std::string &pname, const std::string &key, bool &rval) const;
};
