#pragma once

// ServiceMessage -- a program's settings ([Service.<id>] in urfd.ini) and what goes over its
// connection (ServiceHub.h)
//
// Text messages are JSON objects with a "type", binary ones 20 ms of a call's audio: the
// call's number (32 bit) and 160 samples (8 kHz, 16 bit), all little endian. Pure logic: no
// globals, no lock.
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <cstddef>
#include <chrono>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include <nlohmann/json.hpp>

#include "StationTable.h"

struct SService
{
	std::string id;			// the section's name after "Service."
	std::string token;
	std::string name;		// M17 destination, upper case; may be empty
	std::string callsign;	// who is on the air; may be empty without announce
	std::string modules;	// where it announces and listens
	std::vector<uint32_t> numbers;	// DMR IDs it answers
	// its rights (Allow)
	bool text = false, voice = false, announce = false, listen = false, position = false, access = false, credentials = false;
	bool links = false;		// also for stations that come in over a DMR network
	unsigned rate = 30;		// texts a minute
	unsigned calls = 2;		// voice calls at the same time

	std::vector<std::string> Allow(void) const;	// the rights by their names
};

using ServiceKeys = std::map<std::string, std::string>;	// a section: key, value

bool IsServiceKey(const std::string &key);
// whether it can be a service's id: letters, digits, '-' and '_'
bool IsServiceId(const std::string &id);
// One section by itself; modules: the reflector's. What is wrong with it goes to errors, what
// does nothing to warnings, both as key (empty: the section) and text; the texts never have
// the token. false with an error
using ServiceRemarks = std::vector<std::pair<std::string, std::string>>;
// a list of DMR IDs that are urfd's own, of a service or [APRS]; what is wrong with one goes to errors
std::vector<uint32_t> ParseNumbers(const std::string &list, ServiceRemarks &errors);
bool ParseService(const std::string &id, const ServiceKeys &keys, const std::string &modules, SService &service, ServiceRemarks &errors, ServiceRemarks &warnings);

constexpr size_t kServiceTextMax = 16 * 1024;	// bytes of a JSON message
constexpr size_t kServiceSamples = 160;
constexpr size_t kServiceAudioLen = 4 + 2 * kServiceSamples;

// one message, that may come in pieces
class CServiceInput
{
public:
	enum class EState { more, whole, toolong };
	EState Add(bool binary, const char *data, size_t len, bool last);
	std::string Take(void) { std::string s; s.swap(m_Data); return s; }

private:
	std::string m_Data;
};

// false when the text is no JSON object with a type
bool ParseServiceText(const std::string &text, nlohmann::json &message);
// false when it does not have the one length
bool ParseServiceAudio(const std::string &data, uint32_t &call, int16_t (&pcm)[kServiceSamples]);

// a text or call of the program
struct SServiceText
{
	SStationId from, to;	// from: one of the service's numbers or its name
	std::string text;		// of a text
};
// What is wrong with it, empty when nothing is. A field of another type than it has to be is
// an exception of nlohmann::json
std::string ParseParties(const nlohmann::json &message, const SService &service, SServiceText &out);
std::string ParseSendText(const nlohmann::json &message, const SService &service, SServiceText &out);

// Rate: at most so many within a minute
class CServiceRate
{
public:
	bool Take(unsigned rate, std::chrono::steady_clock::time_point now);

private:
	std::deque<std::chrono::steady_clock::time_point> m_Taken;
};

// callsigns and texts come from the air: invalid UTF-8 is replaced
std::string ServiceText(const nlohmann::json &message);
std::string ServiceAudio(uint32_t call, const int16_t *pcm);
// an answer to a message of the program, with its ref when it had one
nlohmann::json ServiceAnswer(const char *type, const nlohmann::json &ref);
nlohmann::json ServiceError(const nlohmann::json &ref, const std::string &reason);
