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

#include <string>

#pragma once

// where the configuration keeps a module's talkgroup ([Modules] TG<M> = <number>)
inline std::string ModuleTGKey(char module) { return std::string("ModuleTG") + module; }
// [Modules] Protocols<M>: the protocols module M is open to, as written there
inline std::string ModuleProtocolsKey(char module) { return std::string("ModuleProtocols") + module; }
// [Modules] HideUnlisted: the modules whose talkers without an ID database entry are not shown
inline const std::string ModuleHideUnlistedKey = "ModuleHideUnlisted";
// [Modules] MaxTx and MaxTx<M>: the seconds a transmission may last (0 = no limit)
inline const std::string ModuleMaxTxKey = "ModuleMaxTx";
inline std::string ModuleMaxTxKeyOf(char module) { return ModuleMaxTxKey + module; }

// configuration key names
struct SJsonKeys {
	struct DCS { const std::string port, enable, peercallsign; }
	dcs { "DCSPort", "DCSEnable", "DCSPeerCallsign" };

	struct PORTENABLE { const std::string port, enable; }
	dextra { "DExtraPort", "DExtraEnable" },
	dmrplus { "DMRPlusPort", "DMRPlusEnable" },
	dplus { "DPlusPort", "DPlusEnable" };

	struct M17 { const std::string port, enable, callsign; }
	m17 { "M17Port", "M17Enable", "M17Callsign" };

	struct URF { const std::string port, enable, interlinkversion; }
	urf { "URFPort", "URFEnable", "URFInterlinkVersion" };

	struct G3 { const std::string enable; }
	g3 { "G3Enable" };

	struct XLXPEER { const std::string enable, port, peercallsign; }
	xlxpeer { "bmEnable", "bmPort", "bmPeerCallsign" };

	struct MMDVM { const std::string port, fallbackdmrid, enable, requireauth, dynamictimeout; }
	mmdvm { "MMDVMPort", "mmdvmFallbackDmrId", "MMDVMEnable", "mmdvmRequireAuth", "mmdvmDynamicTimeout" };

	struct NAMES { const std::string callsign, bootstrap, url, email, country, sponsor; }
	names { "Callsign", "bootstrap", "DashboardUrl", "SysopEmail", "Country", "Sponsor" };

	struct IP { const std::string ipv4bind, ipv4address, ipv6bind, ipv6address, ipv4fixed, ipv6fixed, checkurl, checkinterval; }
	ip { "ipv4bind", "IPv4Address", "ipv6bind", "IPv6Address", "IPv4Fixed", "IPv6Fixed", "IPCheckUrl", "IPCheckInterval" };

	struct TC { const std::string port, bind, modules, password, automatic; }
	tc { "tcport", "tcbind", "TranscodedModules", "tcpassword", "tcauto" };

	struct MODULES { const std::string modules, descriptor[26]; }
	modules { "Modules",
		"DescriptionA", "DescriptionB", "DescriptionC", "DescriptionD", "DescriptionE", "DescriptionF", "DescriptionG", "DescriptionH", "DescriptionI", "DescriptionJ", "DescriptionK", "DescriptionL", "DescriptionM", "DescriptionN", "DescriptionO", "DescriptionP", "DescriptionQ", "DescriptionR", "DescriptionS", "DescriptionT", "DescriptionU", "DescriptionV", "DescriptionW", "DescriptionX", "DescriptionY", "DescriptionZ" };

	struct USRP { const std::string enable, ip, txport, rxport, module, callsign, filepath, rxgain, txgain; }
	usrp { "usrpEnable", "usrpIpAddress", "urspTxPort", "usrpRxPort", "usrpModule", "usrpCallsign", "usrpFilePath", "usrpRxGain", "usrpTxGain" };

	struct P25NXDN { const std::string port, autolinkmod, reflectorid, enable; }
	p25 { "P25Port",  "P25AutolinkMod",   "P25ReflectorID",  "P25Enable" };

	struct NXDN { const std::string port, autolinkmod, reflectorid, enable, fallbacknxdnid, moduledstidbase; }
	nxdn { "NXDNPort", "NXDNAutolinkMod", "NXDNReflectorID", "NXDNEnable", "NXDNFallbackNxdnId", "NXDNModuleDstIdBase" };

	struct YSF { const std::string port, autolinkmod, enabledgid, defaulttxfreq, defaultrxfreq, enable;
		struct YSLREG { const std::string id, name, description; } ysfreflectordb;
		const std::string vwmodules, dgidreturn; }
	ysf { "YSFPort", "YSFAutoLinkMod", "YSFEnableDGID", "YSFDefaultTxFreq", "YSFDefaultRxFreq", "YSFEnable",
		{ "ysfrefdbid", "ysfrefdbname", "ysfrefdbdesc" }, "YSFVWModules", "YSFDGIDReturn" };

	struct DB { const std::string url, mode, refreshmin, filepath; }
	dmriddb   {  "dmrIdDbUrl",  "dmrIdDbMode",  "dmrIdDbRefresh",  "dmrIdDbFilePath" },
	nxdniddb  { "nxdnIdDbUrl", "nxdnIdDbMode", "nxdnIdDbRefresh", "nxdnIdDbFilePath" },
	ysftxrxdb {  "ysfIdDbUrl",  "ysfIdDbMode",  "ysfIdDbRefresh",  "ysfIdDbFilePath" };

	struct ECHO { const std::string enable, module; }
	echo { "EchoEnable", "EchoModule" };

	struct CALLINGHOME { const std::string enable, country, comment, hash, overrideip, server, pushdelay, timeout; }
	callinghome { "chEnable", "chCountry", "chComment", "chHash", "chOverrideIP", "chServer", "chPushDelay", "chTimeout" };

	struct FILES { const std::string pid, white, black, interlink, terminal; }
	files { "pidFilePath", "whitelistFilePath", "blacklistFilePath", "interlinkFilePath", "g3TerminalFilePath" };
	// [MMDVMClient]; [MMDVMClient2] to [MMDVMClient9] use MmdvmClientKeys() in MmdvmClientConfig.h
	struct MMDVMCLIENT { const std::string enable, address, port, localport, dmrid, password, callsign, latitude, longitude, location, description, url, rxfreq, txfreq, software, firmware, fallbackdmrid, blockprotocols, bmapikey, network, privatecalls, privatein, privateids; }
	mmdvmclient { "mmdvmcliEnable", "mmdvmcliAddress", "mmdvmcliPort", "mmdvmcliLocalPort", "mmdvmcliDmrId", "mmdvmcliPassword", "mmdvmcliCallsign", "mmdvmcliLatitude", "mmdvmcliLongitude", "mmdvmcliLocation", "mmdvmcliDescription", "mmdvmcliUrl", "mmdvmcliRxFreq", "mmdvmcliTxFreq", "mmdvmcliSoftware", "mmdvmcliFirmware", "mmdvmcliFallbackDmrId", "mmdvmcliBlockProtocols", "mmdvmcliBmApiKey", "mmdvmcliNetwork", "mmdvmcliPrivateCalls", "mmdvmcliPrivateIn", "mmdvmcliPrivateIds" };
	// [OpenBridge]: a DMR network linked server to server (OpenBridgeProtocol.h)
	struct OPENBRIDGE { const std::string enable, address, port, localport, networkid, sourceserver, peerid, passphrase, dialect, autoupgrade, preservesourcepeer, fallbackdmrid, blockprotocols, network, privatecalls, privatein, privateids; }
	openbridge { "obpEnable", "obpAddress", "obpPort", "obpLocalPort", "obpNetworkId", "obpSourceServer", "obpPeerId", "obpPassphrase", "obpDialect", "obpAutoUpgrade", "obpPreserveSourcePeer", "obpFallbackDmrId", "obpBlockProtocols", "obpNetwork", "obpPrivateCalls", "obpPrivateIn", "obpPrivateIds" };
	struct SVX { const std::string enable, host, port, callsign, password, blockprotocols, rxgain, txgain, software, udpheartbeat; }
	svx { "svxEnable", "svxHost", "svxPort", "svxCallsign", "svxPassword", "svxBlockProtocols", "svxRxGain", "svxTxGain", "svxSoftware", "svxUdpHeartbeatInterval" };
	struct SVXS { const std::string enable, port, blockprotocols, rxgain, txgain, udpheartbeat; }
	svxs { "svxsEnable", "svxsPort", "svxsBlockProtocols", "svxsRxGain", "svxsTxGain", "svxsUdpHeartbeatInterval" };
	struct DCSCLIENT { const std::string enable, callsign, blockprotocols; }
	dcsclient { "dcsClientEnable", "dcsClientCallsign", "dcsClientBlockProtocols" };
	struct YSFCLIENT { const std::string enable, callsign, blockprotocols; }
	ysfclient { "ysfClientEnable", "ysfClientCallsign", "ysfClientBlockProtocols" };
	struct DEXTRACLIENT { const std::string enable, callsign, blockprotocols; }
	dextraclient { "dextraClientEnable", "dextraClientCallsign", "dextraClientBlockProtocols" };
	struct DPLUSCLIENT { const std::string enable, callsign, blockprotocols; }
	dplusclient { "dplusClientEnable", "dplusClientCallsign", "dplusClientBlockProtocols" };
	struct PLUGINS { const std::string load; }
	plugins { "pluginsLoad" };
	struct ADMIN { const std::string enable, port, user, password, bindaddress; }
	admin { "adminEnable", "adminPort", "adminUser", "adminPassword", "adminBindAddress" };

	struct CRED { const std::string backend, path, host, port, database, user, password, table, timeout, cachettl, negativettl, cachesize, service; }
	cred { "credBackend", "credPath", "credHost", "credPort", "credDatabase", "credUser", "credPassword", "credTable", "credTimeout", "credCacheTTL", "credNegativeTTL", "credCacheSize", "credService" };

	struct WS { const std::string enable, port, bindaddress, maxclients, queuelen, pinginterval, idletimeout; }
	ws { "wsEnable", "wsPort", "wsBindAddress", "wsMaxClients", "wsQueueLen", "wsPingInterval", "wsIdleTimeout" };

	// what the dashboard shows, sent to it over the WebSocket
	struct DASHBOARD { const std::string motd, lastheard, lastheardmodule, filter, links, peers, linksip, peersip, ipmask, admin; }
	dashboard { "dashMotd", "dashLastHeard", "dashLastHeardModule", "dashFilter", "dashLinks", "dashPeers", "dashLinksIP", "dashPeersIP", "dashIPMask", "dashAdmin" };

	// the Ham-DHT (URF/mrefd interlinks by name, QuadNet Live): on unless [DHT] Enable = false
	struct DHT { const std::string enable; }
	dht { "dhtEnable" };

	// [APRS]: positions to APRS-IS (Aprs.h); Sources<M> and Precision<M> per module, see below
	struct APRS { const std::string enable, callsign, passcode, server, modules, sources, precision, ssid, latitude, longitude, numbers, standard, interval, messages, ids; }
	aprs { "aprsEnable", "aprsCallsign", "aprsPasscode", "aprsServer", "aprsModules", "aprsSources", "aprsPrecision", "aprsSsid", "aprsLatitude", "aprsLongitude",
		"aprsNumbers", "aprsDefault", "aprsInterval", "aprsMessages", "aprsIds" };	// ids: the Id<n> lines

	// [Private]: private calls and messages ("priv": private is a keyword)
	struct PRIV { const std::string enable, channels, maxtx, locationtimeout, replytimeout, messages, messageformat, translatemessages, formats; }
	priv { "privEnable", "privChannels", "privMaxTx", "privLocationTimeout", "privReplyTimeout", "privMessages", "privMessageFormat", "privTranslateMessages", "privFormats" };

	// [Access]: who may listen and talk (Access.h); enable: the section is there; the rules
	// one per line, in the order of their numbers
	struct ACCESS { const std::string enable, backend, fallback, rules, path, host, port, database, user, password, table, timeout, refresh, service, asktimeout, ontimeout, logindays, loginnet; }
	access { "accessEnable", "accessBackend", "accessDefault", "accessRules",
		"accessPath", "accessHost", "accessPort", "accessDatabase", "accessUser", "accessPassword", "accessTable", "accessTimeout", "accessRefresh",
		"accessService", "accessAskTimeout", "accessOnTimeout", "accessLoginDays", "accessLoginNet" };

	// the [Service.<id>] sections (ServiceHub.h), an object: id to an object of its keys and values
	struct SERVICE { const std::string sections; }
	service { "services" };
};

// [APRS] Sources<M> and Precision<M>: a module's own value, before Sources and Precision
inline std::string AprsSourcesKeyOf(char module) { return std::string("aprsSources") + module; }
inline std::string AprsPrecisionKeyOf(char module) { return std::string("aprsPrecision") + module; }
