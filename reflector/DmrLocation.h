#pragma once

// DmrLocation -- Motorola's registration (ARS) and location (LRRP) messages in DMR packet data
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

using DmrBytes = std::vector<uint8_t>;

////////////////////////////////////////////////////////////////////////////////////////
// registration, UDP port kDmrRegistrationPort

enum class EDmrRegistration { none, on, off };	// off: the radio is switched off
EDmrRegistration DecodeDmrRegistration(const DmrBytes &data);
DmrBytes EncodeRegistrationAck(void);

////////////////////////////////////////////////////////////////////////////////////////
// location, UDP port kDmrPositionPort

// of the requests urfd sends and what the radios answer to them; one that reports by itself has another
constexpr uint32_t kDmrLocationRequest = 0x7FFFFFFF;

// results: the GPS receiver has no position (0x200: it has just started). The request runs all the same (Motorola R7)
constexpr bool IsDmrNoPosition(uint32_t result) { return 0x10 == result || 0x200 == result; }

struct SDmrPosition
{
	double lat = 0.0, lon = 0.0;	// degrees
	std::optional<double> altitude, speed;	// metres, metres per second
	std::optional<unsigned> course;	// degrees
};

struct SDmrLocation
{
	enum class EType { answer, report };	// answer: to a request for reports
	EType type = EType::report;
	std::optional<uint32_t> request;
	uint32_t result = 0;	// 0: accepted, or nothing is wrong
	std::optional<SDmrPosition> position;
};

// false: something else, or damaged
bool DecodeDmrLocation(const DmrBytes &data, SDmrLocation &location);
// a report every so many seconds, and no more of them
DmrBytes EncodeLocationStart(unsigned seconds);
DmrBytes EncodeLocationStop(void);
