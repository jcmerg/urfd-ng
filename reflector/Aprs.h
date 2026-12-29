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
// DMR radios also send their position as data to one of the Numbers (CDmrPrivateProtocol reads
// it, DmrLocation.h): it goes out exact, with speed, course and altitude, by the same queue and
// rate. A station's own settings (AprsStations.h) are for these; its SSID and comment also hold
// on the modules, and one that was switched off is not sent from there either. A service with
// "position" gets each position that went out, as it did. No position is kept, but for the rate
// (up to 30 minutes, in memory alone), nor logged.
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
#include <set>
#include <string>

#include <nlohmann/json.hpp>

#include "AprsMessages.h"
#include "AprsStations.h"
#include "DmrLocation.h"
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
	// of a radio that sent it to one of the Numbers; its ID has a callsign. No I/O either
	// from: where it came from, for the log
	void Report(uint32_t dmrid, const SDmrPosition &pos, const std::string &from);
	// one of the Numbers, while [APRS] is on. Lists and queues only, with any lock held
	bool IsNumber(uint32_t dmrid) const;
	// whether this radio is to report to the number, and how often (seconds)
	bool Asks(uint32_t dmrid, uint32_t number, unsigned &interval) const;
	std::string Numbers(void) const;	// "262999"; empty when [APRS] is off
	// their settings; what a text changed is saved by the thread, soon
	CAprsStations &Stations(void) { return m_Stations; }
	// a text of the station with this callsign: as CAprsStations::Command
	std::optional<std::string> Command(uint32_t dmrid, const std::string &callsign, const std::string &text);
	// Messages: a text of the station to another one on APRS, as CAprsMessages::Send
	std::optional<std::string> Message(uint32_t dmrid, const std::string &callsign, const std::string &text);
	// what came for the radio, which is at this protocol and uses that number (asked every
	// second). ready: it can get one now, then Done
	std::optional<CAprsMessages::SText> NextMessage(const void *where, uint32_t dmrid, uint32_t number, bool ready);
	void RadioGone(const void *where, uint32_t dmrid) { m_Messages.Gone(where, dmrid); }
	void MessageDone(uint64_t key, bool confirmed) { m_Messages.Done(key, confirmed, Now()); }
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
		std::set<uint32_t> numbers;
		bool messages = true;
	};
	// a line for the server, and what the services get when it went out (null: nothing)
	struct SLine
	{
		std::string packet;
		nlohmann::json position;
	};
	// the last packet of a station (APRS source)
	struct SRate
	{
		int64_t sent;                           // steady seconds
		std::string field;                      // the masked position, empty when exact
		double lat, lon;
		std::string from;                       // where it came from, for the log
		std::set<std::string> told;             // logged that one from there does not go out
	};
	static SSettings Read(void);
	// as whom the station has messages, empty: not at all
	std::string MessageSource(uint32_t dmrid, const std::string &callsign) const;
	bool Reports(const SSettings &s, const SPosition &pos) const;
	unsigned Precision(const SSettings &s, char module) const;
	// the rate rule for a packet of 'src' now; records it when it may go (m_Mutex held)
	bool Due(const std::string &src, unsigned level, double lat, double lon);
	// into the queue, when it is due (m_Mutex held)
	void Queue(uint32_t dmrid, const std::string &src, const std::string &packet, unsigned level, double lat, double lon, const std::string &from);
	// for the reports of the modules: an ID of the callsign was switched off by text, the admin page
	// or an Id<n>. What a radio sends as data goes by its own ID
	bool IsOff(const CCallsign &callsign) const;
	void LoadStations(void);
	// writes aprs.dat when a setting changed; an error is logged once, the next try is a minute
	// later or 'now'
	void SaveStations(bool now = false);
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
	std::deque<SLine> m_Queue;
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
	CAprsStations m_Stations;
	CAprsMessages m_Messages { unsigned(std::time(nullptr)) };
	bool m_StationsLoaded = false;      // Start's and Reload's
	std::string m_LastSaveError;        // the thread's; Stop's once that is gone
	int64_t m_NextSave = 0;             // the same
	std::future<void> m_Future;
};
