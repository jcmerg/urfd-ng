#pragma once

// Aprs -- the stations' positions to APRS-IS ([APRS])
//
// CUsers::Location hands every position to Report, which decides whether it goes
// out (module, source, callsign, rate) and queues the packet. A station (its APRS
// source) is sent at most once a minute, and only when it left the field of the
// module's precision (100 m when exact), else every 30 minutes. D-Star's own
// GPS-A packet goes out as the radio sent it on an exact module when its source is
// the talker; any other position is built from the stream's callsign with Ssid. With [APRS]
// Latitude and Longitude the reflector is an object, sent at every login and every
// 30 minutes. A thread of its own
// resolves the server, logs in, sends the queue and reads what the server says
// only to drop it; it reconnects after 5 s, doubling up to 5 min. While it is not
// connected nothing is queued. Report only locks a mutex: APRS-IS never holds up
// voice. The passcode is never logged nor shown.
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <deque>
#include <future>
#include <map>
#include <mutex>
#include <string>

#include <nlohmann/json.hpp>

#include "Position.h"

class CAprs
{
public:
	CAprs() {}
	~CAprs() { Stop(); }

	void Start(void);
	void Stop(void);
	// [APRS] again after a SIGHUP: off closes the connection; a new Callsign, Passcode
	// or Server, or no connection now, connects at once
	void Reload(void);
	// a station's position (caller holds the users lock): checked, queued, no I/O
	void Report(const SPosition &pos);
	// {"enabled","connected","server","sent","last_sent"}: last_sent unix seconds or null
	nlohmann::json Status(void) const;
	// the modules whose stations are reported now, empty when [APRS] is off
	std::string Modules(void) const;

private:
	// [APRS] as read at Start and Reload
	struct SSettings
	{
		bool enabled = false;
		std::string callsign, passcode, server;
		std::string modules;                    // the modules that report
		std::string sources;                    // YSF,M17: the sources switched on everywhere
		std::map<char, std::string> moduleSources;
		unsigned precision = 3;
		std::map<char, unsigned> modulePrecision;
		unsigned ssid = 10;
		std::string reflector;                  // [Names] Callsign, in the comment and the object's name
		std::string url;                        // [Names] DashboardUrl, in the object's comment
		bool object = false;                    // the reflector as an object at lat, lon
		double lat = 0.0, lon = 0.0;
	};
	// the last packet of a station (APRS source)
	struct SRate
	{
		int64_t sent;                           // steady seconds
		std::string field;                      // the masked position, empty when exact
		double lat, lon;
	};
	static SSettings Read(void);
	bool Reports(const SSettings &s, const SPosition &pos) const;
	unsigned Precision(const SSettings &s, char module) const;
	// the rate rule for a packet of 'src' now; records it when it may go (m_Mutex held)
	bool Due(const std::string &src, unsigned level, double lat, double lon);
	static int64_t Now(void);
	static std::string ObjectLine(const SSettings &s);

	void Thread(void);
	// the connection: -1 when there is none (the reason logged when it changed)
	int Connect(const SSettings &s);
	void Session(int fd, const SSettings &s);
	bool SendLine(int fd, const std::string &line);
	void LogState(const std::string &state);
	// m_Run is gone, or a Reload wants the connection anew
	bool Interrupted(void);
	// waits up to 'seconds' for Stop or a Reload that wants a connection now; true when woken
	bool Wait(unsigned seconds);

	mutable std::mutex m_Mutex;
	std::condition_variable m_Wake;
	SSettings m_Settings;
	std::deque<std::string> m_Queue;
	bool m_Run = false;
	bool m_Connected = false;
	bool m_ReconnectNow = false;        // Reload: drop the connection (if any) and connect again now
	bool m_ObjectNow = false;           // Reload changed the object: send it again now
	unsigned m_Backoff = 5;
	uint64_t m_Sent = 0;
	std::time_t m_LastSent = 0;
	std::string m_LastState;            // the last state logged
	std::map<std::string, SRate> m_Rate;    // kept over reconnects and reloads
	int64_t m_RatePruned = 0;
	std::future<void> m_Future;
};
