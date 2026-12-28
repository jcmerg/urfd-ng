// DmrRelay -- which data bursts of a private text message go on to another DMR station
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include "BPTC19696.h"
#include "CRC.h"
#include "DmrRelay.h"
#include "Golay2087.h"

// as in Protocol.h, which pulls in the whole reflector
enum : uint8_t { DT_CSBK = 3, DT_DATA_HEADER = 6, DT_RATE_12 = 7, DT_RATE_34 = 8, DT_RATE_1 = 10 };

// the data type in the burst itself (its slot type, Golay(20,8))
static uint8_t SlotDataType(const uint8_t *b)
{
	const uint8_t st[3] = {
		uint8_t((b[12] << 2) | (b[13] >> 6)),
		uint8_t(((b[13] << 2) & 0xC0) | ((b[19] << 2) & 0x3C) | (b[20] >> 6)),
		uint8_t((b[20] << 2) & 0xF0) };
	return CGolay2087::decode(st) & 0x0F;
}

// the 12 bytes of a control block or header, false when their CRC is wrong. The mask of its
// data type: ETSI TS 102 361-1 V2.5.1, table B.21
static bool Decode(const uint8_t *burst, uint8_t mask, uint8_t *block)
{
	CBPTC19696().decode(burst, block);
	block[10] ^= mask;
	block[11] ^= mask;
	return CCRC::checkCCITT162(block, 12);
}

static uint32_t Id(const uint8_t *p) { return (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | p[2]; }

// A header of a manufacturer (data packet format 15) is the second header of a packet: SAP
// and format, then the manufacturer (ETSI TS 102 361-1, 8.2.1.4). What is in it is not
// public; DSD-FME (dmr_block.c) and sdrtrunk (DMRDataMessageFactory.java) take these for
// encryption headers: Motorola's (0x10) but for SAP 1, its network interface service, and
// every one of Hytera (0x68); DSD-FME Vertex Standard's (0x77) as well
static bool IsPrivacyHeader(const uint8_t *h)
{
	return (0x10 == h[1] && 1 != (h[0] >> 4)) || 0x68 == h[1] || 0x77 == h[1];
}

// no encryption for certain: Motorola's with SAP 1
static bool IsPlainSecondHeader(const uint8_t *h) { return 0x10 == h[1] && 1 == (h[0] >> 4); }

bool RelayedData(const uint8_t *burst, uint8_t dataType, std::string &why, SDataBurst *info)
{
	SDataBurst found;
	uint8_t block[12];
	why.clear();
	switch (dataType)
	{
	case DT_CSBK:
	case DT_DATA_HEADER:
	case DT_RATE_12:
	case DT_RATE_34:
	case DT_RATE_1:
		// or a control block could pass as a block of a message
		if (SlotDataType(burst) != dataType)
			why = "damaged";
		break;
	default:
		why = "a control block that is not carried";
	}
	if (!why.empty())
		return false;

	if (DT_CSBK == dataType)
	{
		// The preamble alone, which goes ahead of a message and wakes the radio: opcode 0x3D,
		// feature set 0 (ETSI TS 102 361-2 V2.4.1, 7.1.2.5). Others disable a radio, for one
		if (!Decode(burst, 0xA5, block))
			why = "damaged";
		else if (0x3D != (block[0] & 0x3F) || 0 != block[1])
			why = "a control block that is not carried";
		else
		{
			found.kind = EDataBurst::preamble;
			if (block[2] & 0x40)
				why = "addressed to a talkgroup";
			found.dst = Id(block + 4);
		}
	}
	else if (DT_DATA_HEADER == dataType)
	{
		// ETSI TS 102 361-1, 8.2.1 and 9.3.17: the low four bits are the data packet format
		if (!Decode(burst, 0xCC, block))
			why = "damaged";
		else if (0x0F == (block[0] & 0x0F))
		{
			found.kind = EDataBurst::second;
			if (!IsPlainSecondHeader(block))
				why = IsPrivacyHeader(block) ? "encrypted" : "a second header of an unknown manufacturer";
		}
		else
		{
			found.kind = EDataBurst::header;
			if (block[0] & 0x80)
				why = "addressed to a talkgroup";
			found.dst = Id(block + 2);
			found.response = (0x01 == (block[0] & 0x0F));
			// SAP 9, proprietary packet data; a response has the SAP of what it answers
			found.secondFollows = (!found.response && 9 == (block[1] >> 4));
		}
	}
	else
		found.kind = EDataBurst::block;
	if (info)
		*info = found;
	return why.empty();
}
