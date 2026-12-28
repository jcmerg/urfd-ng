#pragma once

// DmrBurst -- what DmrData and DmrRelay both read in DMR data bursts (ETSI TS 102 361-1)
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <cstdint>

#include "BPTC19696.h"
#include "CRC.h"

// as in Protocol.h, which pulls in the whole reflector
enum : uint8_t { DT_CSBK = 3, DT_DATA_HEADER = 6, DT_RATE_12 = 7, DT_RATE_34 = 8, DT_RATE_1 = 10 };

inline uint32_t GetDmrId(const uint8_t *p) { return (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | p[2]; }

// both CRC bytes of a control block or header are masked with this (table B.21)
inline uint8_t DmrCrcMask(uint8_t dataType) { return DT_CSBK == dataType ? 0xA5 : 0xCC; }

// the 12 bytes of a control block or header, false when their CRC is wrong
inline bool DecodeDmrControl(const uint8_t *burst, uint8_t dataType, uint8_t block[12])
{
	CBPTC19696().decode(burst, block);
	block[10] ^= DmrCrcMask(dataType);
	block[11] ^= DmrCrcMask(dataType);
	return CCRC::checkCCITT162(block, 12);
}
