#pragma once

// DmrRelay -- which data bursts of a private text message go on to another DMR station
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <cstdint>
#include <string>

enum class EDataBurst { other, preamble, header, second, block };

// What a data burst says of its message
struct SDataBurst
{
	EDataBurst kind = EDataBurst::other;	// other: damaged or a control block
	uint32_t dst = 0;		// the called station, 0: the burst names none (a block, a second header)
	bool response = false;	// the header of a response (the radio's acknowledgement)
	bool secondFollows = false;	// the header announces a second one, which says whether the data is encrypted
};

// Whether a data burst (33 bytes, as a packet with this data type DMR_DT_* has it) may pass;
// if not, why has the reason for the log
bool RelayedData(const uint8_t *burst, uint8_t dataType, std::string &why, SDataBurst *info = nullptr);
