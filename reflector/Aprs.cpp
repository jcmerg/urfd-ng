// Aprs -- the stations' positions to APRS-IS ([APRS])
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <sstream>

#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include "Aprs.h"
#include "AprsPacket.h"
#include "Global.h"
#include "ServiceMessage.h"
#include "ThreadName.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0	// macOS: SIGPIPE is ignored (Main.cpp)
#endif

#define APRS_QUEUE_MAX      100     // packets waiting for the thread, the oldest dropped
#define APRS_BACKOFF_MIN    5u      // seconds before the first reconnect, doubling
#define APRS_BACKOFF_MAX    300u
#define APRS_CONNECT_TIMEOUT 10     // seconds for the TCP connect and a send
#define APRS_SILENCE        120     // seconds without a line from the server (it sends one every 20 s): gone
#define APRS_RATE_MIN       60      // seconds between two packets of a station
#define APRS_RATE_REPEAT    1800    // seconds after which a station that did not move is sent again
#define APRS_MOVED_M        100.0   // metres a station moves to count as moved, when exact
#define APRS_OBJECT_EVERY   1800    // seconds between two objects of the reflector

////////////////////////////////////////////////////////////////////////////////////////
// settings

CAprs::SSettings CAprs::Read(void)
{
	const auto &k = g_Keys.aprs;
	SSettings s;
	s.enabled = g_Configure.Contains(k.enable) && g_Configure.GetBoolean(k.enable);
	auto str = [](const std::string &key) { return g_Configure.Contains(key) ? g_Configure.GetString(key) : std::string(); };
	s.callsign = str(k.callsign);
	s.passcode = str(k.passcode);
	s.server = str(k.server);
	s.modules = str(k.modules);
	s.sources = str(k.sources);
	if (g_Configure.Contains(k.precision))
		s.precision = g_Configure.GetUnsigned(k.precision);
	if (g_Configure.Contains(k.ssid))
		s.ssid = g_Configure.GetUnsigned(k.ssid);
	for (char m = 'A'; m <= 'Z'; m++)
	{
		if (g_Configure.Contains(AprsSourcesKeyOf(m)))
			s.moduleSources[m] = g_Configure.GetString(AprsSourcesKeyOf(m));
		if (g_Configure.Contains(AprsPrecisionKeyOf(m)))
			s.modulePrecision[m] = g_Configure.GetUnsigned(AprsPrecisionKeyOf(m));
	}
	s.reflector = str(g_Keys.names.callsign);
	s.url = str(g_Keys.names.url);
	ServiceRemarks errors;	// inicheck and the start have named them
	for (const uint32_t n : ParseNumbers(str(k.numbers), errors))
		s.numbers.insert(n);
	if (g_Configure.Contains(k.messages))
		s.messages = g_Configure.GetBoolean(k.messages);
	s.object = g_Configure.Contains(k.latitude) && g_Configure.Contains(k.longitude);
	if (s.object)
	{
		s.lat = std::stod(g_Configure.GetString(k.latitude));
		s.lon = std::stod(g_Configure.GetString(k.longitude));
	}
	return s;
}

void CAprs::LoadStations(void)
{
	const auto &k = g_Keys.aprs;
	SAprsSettings standard, station;
	if (g_Configure.Contains(k.standard))
		standard.on = g_Configure.GetBoolean(k.standard);
	if (g_Configure.Contains(k.interval))
		standard.interval = g_Configure.GetUnsigned(k.interval);
	std::map<uint32_t, SAprsSettings> stations;
	std::istringstream lines(g_Configure.Contains(k.ids) ? g_Configure.GetString(k.ids) : "");
	std::string error;
	uint32_t id = 0;
	for (std::string line; std::getline(lines, line); )
		if (ParseAprsId(line, id, station, error))
			stations[id] = station;
	m_Stations.SetIni(standard, std::move(stations));
	// once: after that urfd's own state is the newer one
	if (m_Stations.IsReadable() && m_StationsLoaded)
		return;
	m_StationsLoaded = true;
	const std::string &ini = g_Configure.GetPath();
	const auto slash = ini.rfind('/');
	error = m_Stations.Load((std::string::npos == slash ? std::string() : ini.substr(0, slash + 1)) + "aprs.dat");
	if (!error.empty())
		std::cerr << "APRS: " << error << std::endl;
}

void CAprs::SaveStations(bool now)
{
	if (!now && Now() < m_NextSave)
		return;
	const auto error = m_Stations.Save();
	if (!error.empty() && error != m_LastSaveError)
		std::cerr << "APRS: " << error << "; until it can, the stations' new settings are gone after a restart" << std::endl;
	m_LastSaveError = error;
	m_NextSave = error.empty() ? 0 : Now() + 60;
}

// on a module of Modules, from D-Star or DMR, or from YSF or M17 where Sources<M>
// (else Sources) has them; never a station without a callsign, nor one heard over an
// interlink (the reflector it talks on reports it)
bool CAprs::Reports(const SSettings &s, const SPosition &pos) const
{
	if (!s.enabled || pos.interlink || ' ' == pos.module || std::string::npos == s.modules.find(pos.module))
		return false;
	if (EPositionSource::ysf == pos.source || EPositionSource::m17 == pos.source)
	{
		const auto it = s.moduleSources.find(pos.module);
		const std::string &list = (s.moduleSources.end() == it) ? s.sources : it->second;
		if (std::string::npos == list.find(EPositionSource::ysf == pos.source ? "YSF" : "M17"))
			return false;
	}
	if (!std::isfinite(pos.lat) || !std::isfinite(pos.lon) || pos.lat < -90.0 || pos.lat >= 90.0 || pos.lon < -180.0 || pos.lon >= 180.0)
		return false;
	// a DMR ID the database does not know (yet) has the neutral callsign
	return pos.callsign.GetBase() != UNKNOWN_CALLSIGN;
}

unsigned CAprs::Precision(const SSettings &s, char module) const
{
	const auto it = s.modulePrecision.find(module);
	return (s.modulePrecision.end() == it) ? s.precision : it->second;
}

// the callsign of a GPS-A packet without SSID, upper case: "n0call-9>API51,..." -> "N0CALL"
static std::string GpsaBase(const std::string &gpsa)
{
	std::string b = gpsa.substr(0, std::min(gpsa.find('>'), gpsa.find('-')));
	for (auto &c : b)
		c = char(std::toupper((unsigned char)c));
	return b;
}

int64_t CAprs::Now(void)
{
	return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// metres between two positions (haversine)
static double Distance(double lat1, double lon1, double lat2, double lon2)
{
	const double r = 3.14159265358979323846 / 180.0;
	const double dlat = (lat2 - lat1) * r, dlon = (lon2 - lon1) * r;
	const double a = std::sin(dlat / 2) * std::sin(dlat / 2) + std::cos(lat1 * r) * std::cos(lat2 * r) * std::sin(dlon / 2) * std::sin(dlon / 2);
	return 2.0 * 6371000.0 * std::asin(std::min(1.0, std::sqrt(a)));
}

// once a minute at most; again only when it left the field of the precision (moved
// 100 m when exact), else after 30 minutes
bool CAprs::Due(const std::string &src, unsigned level, double lat, double lon)
{
	const int64_t now = Now();
	// a station last sent 30 minutes ago would go out anyway: forget it
	if (now - m_RatePruned >= APRS_RATE_MIN)
	{
		m_RatePruned = now;
		for (auto it = m_Rate.begin(); it != m_Rate.end();)
			it = (now - it->second.sent >= APRS_RATE_REPEAT) ? m_Rate.erase(it) : std::next(it);
	}
	const std::string field = level ? AprsLat(lat, level) + AprsLon(lon, level) : std::string();
	const auto it = m_Rate.find(src);
	if (m_Rate.end() != it)
	{
		const SRate &r = it->second;
		if (now - r.sent < APRS_RATE_MIN)
			return false;
		const bool moved = level ? (field != r.field) : (!r.field.empty() || Distance(r.lat, r.lon, lat, lon) >= APRS_MOVED_M);
		if (!moved && now - r.sent < APRS_RATE_REPEAT)
			return false;
	}
	m_Rate[src] = SRate{ now, field, lat, lon, "", {} };
	return true;
}

// ";NAME     *DDHHMMz" exact position, "Modules AB <DashboardUrl>"; empty without coordinates.
// The URL only when all of it fits in the comment: a cut one would be a broken link.
std::string CAprs::ObjectLine(const SSettings &s)
{
	if (!s.object)
		return std::string();
	std::string comment = s.modules.empty() ? "" : "Modules " + s.modules;
	const std::string url = (comment.empty() ? "" : " ") + s.url;
	if (comment.size() + url.size() <= APRS_COMMENT_LEN)
		comment += url;
	return AprsObject(s.callsign, s.reflector, std::time(nullptr), s.lat, s.lon, comment);
}

////////////////////////////////////////////////////////////////////////////////////////
// operation

void CAprs::Start(void)
{
	LoadStations();
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Settings = Read();
		m_Run = true;
		m_Backoff = APRS_BACKOFF_MIN;
	}
	if (m_Settings.enabled && m_Settings.modules.empty() && m_Settings.numbers.empty())
		std::cout << "APRS: [APRS] Modules and Numbers are empty, no position is reported" << std::endl;
	try
	{
		// always: a reload may switch it on
		m_Future = std::async(std::launch::async, &CAprs::Thread, this);
	}
	catch (const std::exception &e)
	{
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			m_Run = false;
		}
		std::cerr << "APRS: cannot start its thread: " << e.what() << std::endl;
	}
}

void CAprs::Stop(void)
{
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Run = false;
	}
	m_Wake.notify_all();
	if (m_Future.valid())
		m_Future.get();
	SaveStations(true);
}

void CAprs::Reload(void)
{
	LoadStations();
	SSettings s = Read();
	bool off = false;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		const bool login = s.callsign != m_Settings.callsign || s.passcode != m_Settings.passcode || s.server != m_Settings.server;
		const bool was = m_Settings.enabled;
		// the object changed: sent again at once
		if (s.object != m_Settings.object || s.lat != m_Settings.lat || s.lon != m_Settings.lon
		 || s.modules != m_Settings.modules || s.reflector != m_Settings.reflector || s.url != m_Settings.url)
			m_ObjectNow = true;
		m_Settings = s;	// the stations' rate (m_Rate) stays
		if (!s.enabled)
		{
			off = was;
			m_LastState.clear();	// switched on again, the state is logged anew
			m_ReconnectNow = true;	// ends the connection
			m_Queue.clear();
		}
		else if (!m_Connected || login)
		{
			m_ReconnectNow = true;
			m_Backoff = APRS_BACKOFF_MIN;
		}
	}
	m_Wake.notify_all();
	if (!s.enabled || !s.messages || s.numbers.empty())
		m_Messages.Clear();
	// not under m_Mutex: a stalled stdout must not hold Report (voice) up
	if (off)
		std::cout << "APRS: switched off" << std::endl;
}

bool CAprs::IsOff(const CCallsign &callsign) const
{
	bool unknown = false;
	const auto off = m_Stations.Off(unknown);
	const std::string base = callsign.GetBase();
	return unknown || std::any_of(off.begin(), off.end(), [&](uint32_t id) { return id == callsign.GetDmrid() || CCallsign("", id).GetBase() == base; });
}

void CAprs::Queue(uint32_t dmrid, const std::string &src, const std::string &packet, unsigned level, double lat, double lon, const std::string &from)
{
	if (src.empty() || packet.empty())
		return;
	const std::string who = "APRS: " + src + (dmrid ? " (" + std::to_string(dmrid) + ")" : "") + ": its position ";
	const bool due = Due(src, level, lat, lon);
	SRate &r = m_Rate[src];
	if (!due)
	{
		// one line for each source until the station goes out again; two radios can be one station
		const int64_t ago = Now() - r.sent;
		if ((ago >= APRS_RATE_MIN || from != r.from) && r.told.insert(from).second)
			std::cout << who << "from " << from << " does not go out, it was sent " << ago << " s ago from " << r.from << (ago >= APRS_RATE_MIN ? " and has not moved" : "") << std::endl;
		return;
	}
	r.from = from;
	std::cout << who << "goes out, from " << from << std::endl;
	nlohmann::json station = { { "call", src } };
	if (dmrid)
		station["id"] = dmrid;
	m_Queue.push_back({ packet, { { "type", "position" }, { "from", station }, { "lat", AprsSent(lat, level) }, { "lon", AprsSent(lon, level) }, { "precision", level } } });
	while (m_Queue.size() > APRS_QUEUE_MAX)
		m_Queue.pop_front();
}

void CAprs::Report(uint32_t dmrid, const SDmrPosition &pos, const std::string &from)
{
	const CCallsign callsign("", dmrid);
	const auto station = m_Stations.Get(dmrid);
	if (!station.on)
		return;
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (!m_Connected || !m_Settings.enabled)
		return;
	const std::string src = AprsSource(callsign.GetBase(), station.ssid.value_or(m_Settings.ssid));
	const std::string text = station.text.empty() ? "via " + m_Settings.reflector : station.text;
	Queue(dmrid, src, AprsPosition(src, pos.lat, pos.lon, 0, AprsMotion(pos.speed, pos.course, pos.altitude) + text), 0, pos.lat, pos.lon, from);
}

bool CAprs::IsNumber(uint32_t dmrid) const
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	return m_Settings.enabled && m_Settings.numbers.count(dmrid);
}

bool CAprs::Asks(uint32_t dmrid, uint32_t number, unsigned &interval) const
{
	const auto station = m_Stations.Get(dmrid);
	interval = station.interval;
	return station.on && IsNumber(number);
}

std::string CAprs::MessageSource(uint32_t dmrid, const std::string &callsign) const
{
	const auto station = m_Stations.Get(dmrid);
	std::lock_guard<std::mutex> lock(m_Mutex);
	return station.on && m_Settings.enabled && m_Settings.messages ? AprsSource(callsign, station.ssid.value_or(m_Settings.ssid)) : "";
}

std::optional<std::string> CAprs::Message(uint32_t dmrid, const std::string &callsign, const std::string &text)
{
	bool connected = false;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		if (!m_Settings.enabled || !m_Settings.messages)
			return std::nullopt;
		connected = m_Connected;
	}
	auto answer = m_Messages.Send(dmrid, MessageSource(dmrid, callsign), text, Now());
	if (answer && answer->empty() && !connected)
		answer = "No connection to APRS now, it goes out later";
	return answer;
}

std::optional<CAprsMessages::SText> CAprs::NextMessage(const void *where, uint32_t dmrid, uint32_t number, bool ready)
{
	const std::string source = IsNumber(number) ? MessageSource(dmrid, CCallsign("", dmrid).GetBase()) : "";
	if (source.empty())
	{
		m_Messages.Gone(where, dmrid);
		m_Messages.Cancel(dmrid);	// what it wrote before its APRS OFF
		return std::nullopt;
	}
	m_Messages.Here(where, dmrid, source, Now());
	return ready ? m_Messages.Take(where, dmrid, Now()) : std::nullopt;
}

std::string CAprs::Numbers(void) const
{
	std::string list;
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (m_Settings.enabled)
		for (const uint32_t n : m_Settings.numbers)
			list += (list.empty() ? "" : ",") + std::to_string(n);
	return list;
}

std::optional<std::string> CAprs::Command(uint32_t dmrid, const std::string &callsign, const std::string &text)
{
	std::string call, reflector;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		call = AprsSource(callsign, m_Settings.ssid);
		reflector = m_Settings.reflector;
	}
	return m_Stations.Command(dmrid, text, call, reflector);
}

void CAprs::Report(const SPosition &pos)
{
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		if (!m_Connected || !Reports(m_Settings, pos))
			return;
	}
	if (IsOff(pos.callsign))
		return;
	const uint32_t dmrid = pos.callsign.GetDmrid();
	const auto station = m_Stations.Get(dmrid);
	std::lock_guard<std::mutex> lock(m_Mutex);
	const unsigned level = Precision(m_Settings, pos.module);
	const std::string comment = station.text.empty() ? "via " + m_Settings.reflector + " " + std::string(1, pos.module) : station.text;
	const std::string base = pos.callsign.GetBase();
	std::string src, packet;
	// D-Star GPS-A on an exact module: the radio's own packet, when it is the talker's
	if (EPositionSource::dstar == pos.source && !pos.aprs.empty() && 0 == level && GpsaBase(pos.aprs) == base)
	{
		packet = AprsPassThrough(pos.aprs);
		src = packet.substr(0, packet.find('>'));
	}
	// else rebuilt from the stream's callsign with Ssid, whatever the source: a station is
	// never on APRS-IS under two sources (rounded here, exact from its own gateway)
	if (packet.empty())
	{
		src = AprsSource(base, station.ssid.value_or(m_Settings.ssid));
		if (!src.empty())
			packet = AprsPosition(src, pos.lat, pos.lon, level, comment);
	}
	Queue(dmrid, src, packet, level, pos.lat, pos.lon, std::string("a call on module ") + pos.module);
}

nlohmann::json CAprs::Status(void) const
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	nlohmann::json j;
	j["enabled"] = m_Settings.enabled;
	j["connected"] = m_Connected;
	j["server"] = m_Settings.server;
	j["sent"] = m_Sent;
	j["last_sent"] = m_LastSent ? nlohmann::json(int64_t(m_LastSent)) : nlohmann::json(nullptr);
	return j;
}

std::string CAprs::Modules(void) const
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	return m_Settings.enabled ? m_Settings.modules : std::string();
}

////////////////////////////////////////////////////////////////////////////////////////
// the connection thread

void CAprs::LogState(const std::string &state)
{
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		if (state == m_LastState)
			return;
		m_LastState = state;
	}
	// not under m_Mutex: a stalled stdout must not hold Report (voice) up
	std::cout << "APRS: " << state << std::endl;
}

bool CAprs::Interrupted(void)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	return !m_Run || m_ReconnectNow;
}

bool CAprs::Wait(unsigned seconds)
{
	// in steps of a second, to save what a text changes meanwhile
	while (seconds--)
	{
		SaveStations();
		std::unique_lock<std::mutex> lock(m_Mutex);
		if (m_Wake.wait_for(lock, std::chrono::seconds(1), [this] { return !m_Run || m_ReconnectNow; }))
			return true;
	}
	return false;
}

void CAprs::Thread(void)
{
	SetThreadName("urfd-aprs");
	while (true)
	{
		SSettings s;
		{
			std::unique_lock<std::mutex> lock(m_Mutex);
			m_Wake.wait(lock, [this] { return !m_Run || m_Settings.enabled; });
			if (!m_Run)
				break;
			s = m_Settings;
			m_ReconnectNow = false;
		}
		const int fd = Connect(s);
		if (fd >= 0)
		{
			Session(fd, s);
			close(fd);
		}
		unsigned wait = 0;
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			m_Connected = false;
			m_Queue.clear();	// nothing piles up while there is no connection
			if (m_Run && !m_ReconnectNow && m_Settings.enabled)
			{
				wait = m_Backoff;
				m_Backoff = std::min(m_Backoff * 2, APRS_BACKOFF_MAX);
			}
		}
		if (wait)
			Wait(wait);
	}
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Connected = false;
}

int CAprs::Connect(const SSettings &s)
{
	std::string host;
	uint16_t port = 0;
	if (!CConfigure::SplitAprsServer(s.server, host, port))
	{
		LogState("Server " + s.server + " is not host:port");
		return -1;
	}
	struct addrinfo hints {}, *res = nullptr;
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	const int gai = getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res);
	if (gai)
	{
		LogState("cannot resolve " + host + ": " + gai_strerror(gai) + ", trying again");
		return -1;
	}
	int fd = -1;
	std::string error = "no address";
	for (auto *ai = res; ai && fd < 0; ai = ai->ai_next)
	{
		fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
		if (fd < 0)
		{
			error = strerror(errno);
			continue;
		}
		fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
		int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
		if (rc < 0 && EINPROGRESS == errno)
		{
			// in slices, so Stop does not wait for the whole timeout
			struct pollfd p { fd, POLLOUT, 0 };
			int left = APRS_CONNECT_TIMEOUT * 4;
			rc = -1;
			errno = ETIMEDOUT;
			while (left-- > 0)
			{
				if (Interrupted())
					break;
				const int n = poll(&p, 1, 250);
				if (n > 0)
				{
					int err = 0;
					socklen_t len = sizeof(err);
					getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
					rc = err ? -1 : 0;
					errno = err;
					break;
				}
				if (n < 0 && EINTR != errno)
					break;
			}
		}
		if (rc < 0)
		{
			error = strerror(errno);
			close(fd);
			fd = -1;
		}
	}
	freeaddrinfo(res);
	if (fd < 0)
		LogState("cannot connect to " + s.server + ": " + error + ", trying again");
	return fd;
}

bool CAprs::SendLine(int fd, const std::string &line)
{
	const std::string out = line + "\r\n";
	size_t done = 0;
	while (done < out.size())
	{
		const ssize_t n = send(fd, out.data() + done, out.size() - done, MSG_NOSIGNAL);
		if (n > 0)
		{
			done += size_t(n);
			continue;
		}
		if (n < 0 && (EAGAIN == errno || EWOULDBLOCK == errno || EINTR == errno))
		{
			// in slices, so Stop and Reload do not wait for a stuck send
			struct pollfd p { fd, POLLOUT, 0 };
			int left = APRS_CONNECT_TIMEOUT * 4, ready = 0;
			while (left-- > 0 && !Interrupted() && 0 == (ready = poll(&p, 1, 250)))
				;
			if (ready > 0 || (ready < 0 && EINTR == errno))
				continue;
		}
		return false;
	}
	return true;
}

void CAprs::Session(int fd, const SSettings &s)
{
	std::stringstream version;
	version << g_Version;
	// the login holds the passcode: never logged
	if (!SendLine(fd, "user " + s.callsign + " pass " + s.passcode + " vers urfd " + version.str()))
	{
		if (!Interrupted())	// Stop or Reload: nothing lost
			LogState("lost the connection to " + s.server);
		return;
	}
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Connected = true;
	}
	LogState("connected to " + s.server + " as " + s.callsign);

	std::string rx, filter;
	auto heard = std::chrono::steady_clock::now();
	bool objectDue = true;
	int64_t objectSent = 0;
	while (true)
	{
		struct pollfd p { fd, POLLIN, 0 };
		const int n = poll(&p, 1, 250);
		if (n > 0)
		{
			char buf[1024];
			const ssize_t got = recv(fd, buf, sizeof(buf), 0);
			if (got <= 0 && !(got < 0 && (EAGAIN == errno || EINTR == errno)))
			{
				LogState("lost the connection to " + s.server + ", trying again");
				return;
			}
			if (got > 0)
			{
				heard = std::chrono::steady_clock::now();
				rx.append(buf, size_t(got));
				// the login's answer and the messages count, the rest is dropped
				size_t eol;
				while (std::string::npos != (eol = rx.find('\n')))
				{
					const std::string line = rx.substr(0, eol);
					rx.erase(0, eol + 1);
					if (0 == line.compare(0, 9, "# logresp"))
					{
						if (std::string::npos != line.find(" unverified"))
							std::cout << "APRS: WARNING: the server did not verify " << s.callsign << ", check [APRS] Passcode; packets of an unverified login are dropped" << std::endl;
						std::lock_guard<std::mutex> lock(m_Mutex);
						m_Backoff = APRS_BACKOFF_MIN;
					}
					else
						m_Messages.Line(line, Now());
				}
				if (rx.size() > 4096)
					rx.clear();
			}
		}
		else if (n < 0 && EINTR != errno)
		{
			LogState("lost the connection to " + s.server + ", trying again");
			return;
		}
		if (std::chrono::steady_clock::now() - heard > std::chrono::seconds(APRS_SILENCE))
		{
			LogState("nothing from " + s.server + " for " + std::to_string(APRS_SILENCE) + " s, connecting again");
			return;
		}
		SaveStations();
		// the server sends messages for them; only what changed, it is no packet
		if (const auto now = m_Messages.Filter(Now()); now != filter)
		{
			filter = now;
			if (!SendLine(fd, "#filter " + (filter.empty() ? "default" : filter)) && !Interrupted())
			{
				LogState("lost the connection to " + s.server + ", trying again");
				return;
			}
		}
		std::deque<SLine> out;
		bool off = false, again = false;
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			if (!m_Run)
				return;
			off = !m_Settings.enabled;
			again = m_ReconnectNow;
			if (!off && !again)
			{
				// the reflector first, at login and every 30 minutes (Modules as reloaded)
				if (objectDue || m_ObjectNow || Now() - objectSent >= APRS_OBJECT_EVERY)
				{
					objectDue = m_ObjectNow = false;
					const std::string object = ObjectLine(m_Settings);
					if (!object.empty())
						out.push_back({ object, nullptr });
					objectSent = Now();
				}
				for (auto &packet : m_Queue)
					out.push_back(std::move(packet));
				m_Queue.clear();
			}
		}
		if (!off && !again)
			for (auto &packet : m_Messages.Due(Now()))
				out.push_back({ std::move(packet), nullptr });
		if (off || again)
		{
			LogState(off ? "disconnected from " + s.server : "[APRS] changed, connecting again");
			return;
		}
		for (const auto &line : out)
		{
			if (!SendLine(fd, line.packet))
			{
				if (Interrupted())
					break;	// Stop or Reload: the next round says which
				LogState("lost the connection to " + s.server + ", trying again");
				return;
			}
			if (!line.position.is_null())
				g_Services.SendAll(&SService::position, line.position);
			std::lock_guard<std::mutex> lock(m_Mutex);
			m_Sent++;
			m_LastSent = std::time(nullptr);
		}
	}
}
