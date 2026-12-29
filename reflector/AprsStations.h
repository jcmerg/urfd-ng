#pragma once

// AprsStations -- the settings of the stations that send their position to a number of [APRS],
// and what a radio is asked for (Aprs.h, DmrLocation.h)
//
// CAprsStations: for each value the station itself counts first (by text), then the admin page,
// then Id<n> in urfd.ini, then the default, the admin page's before urfd.ini's. What the first two
// set is kept in aprs.dat beside urfd.ini: IDs and settings, never a time or a position. All of it
// may be called from any thread; only Save writes the file.
// CAprsRadio: one radio's registration and request for reports. Pure logic, the time is passed in.
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "DmrExchange.h"

constexpr unsigned kAprsMinInterval = 60, kAprsMaxInterval = 3600;	// seconds
constexpr size_t kAprsText = 27;	// what APRS_COMMENT_LEN leaves behind course, speed and altitude

// each value only if it was set
struct SAprsSettings
{
	std::optional<bool> on;
	std::optional<unsigned> interval;	// seconds
	std::optional<unsigned> ssid;
	std::optional<std::string> text;	// the packet's comment

	bool IsEmpty(void) const { return !on && !interval && !ssid && !text; }
};

// printable ASCII without '|' and '~', not longer than kAprsText
bool IsAprsText(const std::string &text);
// "1234567; off", "1234568; interval=600; ssid=9; text=on the road": false with why not in error
bool ParseAprsId(const std::string &line, uint32_t &id, SAprsSettings &settings, std::string &error);

class CAprsStations
{
public:
	enum class EBy { station, admin, ini, standard };
	// what counts for one, and who set it (standard: nobody, the default)
	struct SStation
	{
		bool on = true;
		unsigned interval = 300;
		std::optional<unsigned> ssid;	// none: [APRS] Ssid
		std::string text;	// empty: "via <reflector>"
		EBy onBy = EBy::standard, intervalBy = EBy::standard, ssidBy = EBy::standard, textBy = EBy::standard;
	};

	// urfd.ini as read: the default (on, interval), and each Id<n>
	void SetIni(const SAprsSettings &standard, std::map<uint32_t, SAprsSettings> stations);
	// aprs.dat; an error, or an empty string, also when there is none. Until one that cannot be
	// read is put right nobody is on, as nobody knows who switched it off, and it is not written
	std::string Load(const std::string &path);
	bool IsReadable(void) const;
	// writes what changed since; an error or an empty string. After an error the next one tries again
	std::string Save(void);

	SStation Get(uint32_t id) const;
	// those whom one of the three switched off, not the default. unknown: aprs.dat cannot be read
	std::vector<uint32_t> Off(bool &unknown) const;

	// A text of a station to the number: nullopt, it is no command; else it was done and this is
	// the answer. call: as APRS-IS has the station without an SSID of its own, empty: it cannot
	std::optional<std::string> Command(uint32_t id, const std::string &text, const std::string &call, const std::string &reflector);
	static std::string Help(void);

	// for the admin page, all but List with an error or an empty string
	nlohmann::json List(void) const;	// "default", and "stations" by ID; settings and who made them
	std::string SetAdmin(uint32_t id, const SAprsSettings &);	// in place of its earlier ones and the station's own but its "off", empty: none
	std::string SetDefault(const SAprsSettings &);	// on and interval, empty: urfd.ini's

private:
	struct SEntry { SAprsSettings station, admin; };
	SStation Find(uint32_t id) const;	// under m_Mutex
	SAprsSettings Default(void) const;	// under m_Mutex
	std::string Change(void);	// under m_Mutex

	mutable std::mutex m_Mutex;
	std::mutex m_FileMutex;	// one Save at a time, taken before m_Mutex
	std::string m_Path;
	bool m_Unreadable = false, m_Changed = false;
	SAprsSettings m_IniDefault, m_AdminDefault;
	std::map<uint32_t, SAprsSettings> m_Ini;
	std::map<uint32_t, SEntry> m_Stations;
};

class CAprsRadio
{
public:
	enum class ESend { nothing, registered, start, stop };

	// interval: what the radio was asked for last, 0: not known
	explicit CAprsRadio(unsigned interval = 0) : m_Interval(interval) {}
	unsigned Interval(void) const { return m_Interval; }

	// from the radio
	bool Registered(DmrClock::time_point now);	// false: again, the same one
	void SwitchedOff(void);
	bool Refused(void);	// a request for reports; false: it is not asked again
	void Reported(void);	// as it was asked to

	ESend Sending(void) const { return m_Sending; }	// until Ended
	// what to send now, then Ended when it is confirmed or not
	ESend Next(bool on, unsigned interval, DmrClock::time_point now);
	void Ended(EDmrEnd end, DmrClock::time_point now);
	void Busy(DmrClock::time_point now);	// it could not go out

private:
	bool m_Awake = false;		// it can be asked
	bool m_Acknowledge = false;	// its registration
	bool m_Runs = false;		// it reports, for all we know
	bool m_Again = false;		// it refused once since it registered
	unsigned m_Interval;
	ESend m_Sending = ESend::nothing;
	std::optional<DmrClock::time_point> m_Registered;
	DmrClock::time_point m_NotBefore {};
};
