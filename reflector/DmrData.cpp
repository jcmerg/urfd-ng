// DmrData -- packet data of DMR: bursts to a message and back
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later
//
// From ETSI TS 102 361-1 (V2.7.1): headers 8.2.1 and 9.2, confirmed data 8.2.2.2, responses
// 8.2.2.3, rate 3/4 trellis B.2.4, CRCs B.3.8 to B.3.10 with their masks in table B.21; the
// preamble TS 102 361-2, 7.1.2.5. Checked against bursts off the air, see tests/unit/t_dmr_data.cpp.
// Which rates radios take was measured by RadioFoundry (docs/spec/dmr-data.md, 12.9): a
// MOTOTRBO reads confirmed data at rate 3/4 but not 1/2, and unconfirmed at 1/2 but not 3/4

#include <algorithm>
#include <cstring>

#include "BPTC19696.h"
#include "CRC.h"
#include "DmrData.h"
#include "Golay2087.h"

// as in Protocol.h, which pulls in the whole reflector
enum : uint8_t { DT_CSBK = 3, DT_DATA_HEADER = 6, DT_RATE_12 = 7, DT_RATE_34 = 8, DT_RATE_1 = 10 };
enum : uint8_t { DPF_RESPONSE = 1, DPF_UNCONFIRMED = 2, DPF_CONFIRMED = 3, DPF_DEFINED_SHORT = 13, DPF_PROPRIETARY = 15 };

// a manufacturer's second header follows
static constexpr uint8_t SAP_PROPRIETARY = 9;

static constexpr size_t kMaxBlocks = 127;	// 7 bits in the header
static constexpr size_t kCrcSize = 4;		// the CRC-32 at the end of the last block

// bytes in a block, 0: no data block
static size_t BlockSize(uint8_t rate)
{
	switch (rate)
	{
	case DT_RATE_12: return 12;
	case DT_RATE_34: return 18;
	case DT_RATE_1:  return 24;
	default:         return 0;
	}
}

static uint16_t Crc9Mask(uint8_t rate)
{
	return DT_RATE_12 == rate ? 0x0F0 : DT_RATE_34 == rate ? 0x1FF : 0x10F;
}

static uint32_t GetId(const uint8_t *p) { return (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | p[2]; }

static void PutId(uint8_t *p, uint32_t id)
{
	p[0] = uint8_t(id >> 16);
	p[1] = uint8_t(id >> 8);
	p[2] = uint8_t(id);
}

static bool GetBit(const uint8_t *p, size_t i) { return p[i / 8] & (0x80 >> (i % 8)); }

static void SetBit(uint8_t *p, size_t i, bool value)
{
	const uint8_t mask = 0x80 >> (i % 8);
	p[i / 8] = value ? p[i / 8] | mask : p[i / 8] & ~mask;
}

// the 196 bits of the payload are 98 before and 98 behind sync and slot type
static size_t PayloadBit(size_t i) { return i < 98 ? i : i + 68; }

////////////////////////////////////////////////////////////////////////////////////////
// CRCs

// x^9 + x^6 + x^4 + x^3 + 1 over the data and the 7 bit serial number, inverted
uint16_t DmrCrc9(const uint8_t *data, size_t length, uint8_t serial)
{
	uint16_t crc = 0;
	const uint8_t last = serial << 1;
	for (size_t i = 0; i < 8 * length + 7; i++)
	{
		const bool bit = i < 8 * length ? GetBit(data, i) : GetBit(&last, i - 8 * length);
		const bool feedback = bool(crc & 0x100) != bit;
		crc = (crc << 1) & 0x1FF;
		if (feedback)
			crc ^= 0x059;
	}
	return crc ^ 0x1FF;
}

// the bytes of each 16 bit word swapped
uint32_t DmrCrc32(const uint8_t *data, size_t length)
{
	uint32_t crc = 0;
	for (size_t i = 0; i < length; i++)
	{
		crc ^= uint32_t(data[i ^ 1]) << 24;
		for (int bit = 0; bit < 8; bit++)
			crc = (crc & 0x80000000U) ? (crc << 1) ^ 0x04C11DB7U : crc << 1;
	}
	return crc;
}

////////////////////////////////////////////////////////////////////////////////////////
// Rate 3/4: 48 tribits and a closing 0 to 49 points of two dibits each, interleaved

// the point for the last tribit and this one
static const uint8_t TRELLIS_POINT[8][8] = {
	{ 0, 8, 4, 12, 2, 10, 6, 14 }, { 4, 12, 2, 10, 6, 14, 0, 8 }, { 1, 9, 5, 13, 3, 11, 7, 15 }, { 5, 13, 3, 11, 7, 15, 1, 9 },
	{ 3, 11, 7, 15, 1, 9, 5, 13 }, { 7, 15, 1, 9, 5, 13, 3, 11 }, { 2, 10, 6, 14, 0, 8, 4, 12 }, { 6, 14, 0, 8, 4, 12, 2, 10 } };
// the four bits of a point
static const uint8_t TRELLIS_BITS[16] = { 0x2, 0xA, 0x7, 0xF, 0xE, 0x6, 0xB, 0x3, 0xD, 0x5, 0x8, 0x0, 0x1, 0x9, 0x4, 0xC };

static constexpr size_t kPoints = 49;

// where bit i of the points is in the burst: they go out in four runs of every fourth one
static size_t TrellisBit(size_t i)
{
	const size_t point = i / 4;
	const size_t run = point % 4;
	return PayloadBit(4 * (point / 4 + (run ? 13 + 12 * (run - 1) : 0)) + i % 4);
}

void DmrEncodeTrellis(const uint8_t block[18], uint8_t burst[33])
{
	uint8_t last = 0;
	for (size_t t = 0; t < kPoints; t++)
	{
		uint8_t tribit = 0;
		for (size_t i = 0; i < 3 && t + 1 < kPoints; i++)
			tribit = (tribit << 1) | GetBit(block, 3 * t + i);
		const uint8_t bits = TRELLIS_BITS[TRELLIS_POINT[last][tribit]];
		for (size_t i = 0; i < 4; i++)
			SetBit(burst, TrellisBit(4 * t + i), bits & (8 >> i));
		last = tribit;
	}
}

// the most likely path (Viterbi). Whether it is right only the CRCs tell
void DmrDecodeTrellis(const uint8_t burst[33], uint8_t block[18])
{
	uint8_t from[kPoints][8];
	unsigned cost[8] = { 0, 1000, 1000, 1000, 1000, 1000, 1000, 1000 };
	for (size_t t = 0; t < kPoints; t++)
	{
		uint8_t received = 0;
		for (size_t i = 0; i < 4; i++)
			received = (received << 1) | GetBit(burst, TrellisBit(4 * t + i));
		unsigned next[8];
		for (uint8_t tribit = 0; tribit < 8; tribit++)
		{
			next[tribit] = ~0U;
			for (uint8_t last = 0; last < 8; last++)
			{
				unsigned c = cost[last];
				for (uint8_t wrong = TRELLIS_BITS[TRELLIS_POINT[last][tribit]] ^ received; wrong; wrong &= wrong - 1)
					c++;
				if (c < next[tribit])
				{
					next[tribit] = c;
					from[t][tribit] = last;
				}
			}
		}
		std::copy(next, next + 8, cost);
	}
	uint8_t tribit = 0;		// the closing one
	for (size_t t = kPoints - 1; t > 0; t--)
	{
		tribit = from[t][tribit];
		for (size_t i = 0; i < 3; i++)
			SetBit(block, 3 * (t - 1) + i, tribit & (4 >> i));
	}
}

////////////////////////////////////////////////////////////////////////////////////////
// Blocks in bursts

static void DecodeBlock(uint8_t rate, const uint8_t *burst, uint8_t *block)
{
	if (DT_RATE_34 == rate)
		DmrDecodeTrellis(burst, block);
	else if (DT_RATE_1 == rate)
	{
		// no error correction, bits 96 to 99 are not used (as DSD-FME, dmr_dburst.c, and ok-dmrlib, burst.py, read it)
		for (size_t i = 0; i < 192; i++)
			SetBit(block, i, GetBit(burst, PayloadBit(i < 96 ? i : i + 4)));
	}
	else
		CBPTC19696().decode(burst, block);
}

static SDmrBurst Burst(uint8_t dataType, const uint8_t *block, uint8_t colourCode)
{
	SDmrBurst b { dataType, {} };
	if (DT_RATE_34 == dataType)
		DmrEncodeTrellis(block, b.data);
	else if (DT_RATE_1 == dataType)
	{
		for (size_t i = 0; i < 192; i++)
			SetBit(b.data, PayloadBit(i < 96 ? i : i + 4), GetBit(block, i));
	}
	else
		CBPTC19696().encode(block, b.data);

	// the sync of a base station's data, and the slot type around it
	static const uint8_t sync[7] = { 0x0D, 0xFF, 0x57, 0xD7, 0x5D, 0xF5, 0xD0 };
	uint8_t st[3] = { uint8_t((colourCode << 4) | dataType), 0, 0 };
	CGolay2087::encode(st);
	memcpy(b.data + 14, sync + 1, 5);
	b.data[12] = (b.data[12] & 0xC0) | (st[0] >> 2);
	b.data[13] = ((st[0] << 6) & 0xC0) | ((st[1] >> 2) & 0x30) | sync[0];
	b.data[19] = sync[6] | ((st[1] >> 2) & 0x0F);
	b.data[20] = (b.data[20] & 0x03) | ((st[1] << 6) & 0xC0) | ((st[2] >> 2) & 0x3C);
	return b;
}

// a header or control block: ten bytes and their CRC with the mask of its data type
static SDmrBurst ControlBurst(uint8_t dataType, uint8_t *block, uint8_t colourCode)
{
	const uint8_t mask = DT_CSBK == dataType ? 0xA5 : 0xCC;
	CCRC::addCCITT162(block, 12);
	block[10] ^= mask;
	block[11] ^= mask;
	return Burst(dataType, block, colourCode);
}

static void AddPreambles(std::vector<SDmrBurst> &bursts, const SDmrMessage &msg, uint8_t colourCode, size_t count, size_t behind)
{
	for (size_t i = 1; i <= count; i++)
	{
		// data follows to one station, and how many bursts
		uint8_t block[12] = { 0x80 | 0x3D, 0, 0x80, uint8_t(std::min<size_t>(255, count - i + behind)) };
		PutId(block + 4, msg.dst);
		PutId(block + 7, msg.src);
		bursts.push_back(ControlBurst(DT_CSBK, block, colourCode));
	}
}

////////////////////////////////////////////////////////////////////////////////////////
// Bursts to a message

bool CDmrDataAssembler::End(EDmrDataError error)
{
	m_Collecting = false;
	m_Error = error;
	return true;
}

bool CDmrDataAssembler::Add(uint8_t dataType, const uint8_t burst[33])
{
	if (DT_DATA_HEADER == dataType)
		return Header(burst);
	if (!m_Collecting || 0 == BlockSize(dataType))
		return false;
	if (0 == m_Msg.rate)
		m_Msg.rate = dataType;
	// all blocks of a packet have the same rate (TS 102 361-3, 5.3)
	return dataType == m_Msg.rate && Block(burst);
}

bool CDmrDataAssembler::Header(const uint8_t *burst)
{
	uint8_t h[12];
	CBPTC19696().decode(burst, h);
	h[10] ^= 0xCC;
	h[11] ^= 0xCC;
	if (!CCRC::checkCCITT162(h, 12))
	{
		if (!m_Collecting)
			m_Msg = SDmrMessage();
		return End(EDmrDataError::crc);
	}
	const uint8_t dpf = h[0] & 0x0F;
	// A manufacturer's header is the second one of a packet (8.2.1.4) and names no stations: the
	// message keeps its own. Behind one that has ended, or without a first header, it is nothing
	if (DPF_PROPRIETARY == dpf)
		return m_Collecting && End(EDmrDataError::manufacturer);

	m_Msg = SDmrMessage();
	m_Msg.dpf = dpf;
	m_Msg.wantsAck = h[0] & 0x40;
	m_Msg.sap = h[1] >> 4;
	m_Msg.dst = GetId(h + 2);
	m_Msg.src = GetId(h + 5);
	m_Total = h[8] & 0x7F;
	m_Pad = 0;
	switch (dpf)
	{
	case DPF_RESPONSE:
		m_Msg.response = h[9];
		m_Msg.rate = DT_RATE_12;	// the only one for its block (8.2.2.3)
		break;
	case DPF_UNCONFIRMED:
	case DPF_CONFIRMED:
		// neither the resynchronize flag (h[9] bit 7) nor a cleared first try flag (h[8] bit 7) is an error
		m_Pad = (h[0] & 0x10) | (h[1] & 0x0F);
		m_Msg.confirmed = DPF_CONFIRMED == dpf;
		if (m_Msg.confirmed)
			m_Msg.ns = (h[9] >> 4) & 7;
		break;
	case DPF_DEFINED_SHORT:
		m_Total = (h[0] & 0x30) | (h[1] & 0x0F);
		m_Pad = h[9] / 8;
		m_Msg.shortFormat = h[8] >> 2;
		m_Msg.padBits = h[9] % 8;
		break;
	default:
		return End(EDmrDataError::unsupported);
	}
	if (h[0] & 0x80)
		return End(EDmrDataError::unsupported);
	if (SAP_PROPRIETARY == m_Msg.sap)
		return End(EDmrDataError::manufacturer);
	if (0 == m_Total)
		return End(DPF_RESPONSE == dpf ? EDmrDataError::none : EDmrDataError::unsupported);

	m_Collecting = true;
	m_Error = EDmrDataError::incomplete;
	m_Good = m_Damaged = 0;
	m_Have.assign(m_Total, false);
	m_Data.clear();
	return false;
}

// a block with serial number and CRC-9 in front
static bool IsNumbered(const uint8_t *block, uint8_t rate, size_t total)
{
	const uint8_t serial = block[0] >> 1;
	const uint16_t crc = (uint16_t(block[0] & 1) << 8) | block[1];
	return serial < total && crc == (DmrCrc9(block + 2, BlockSize(rate) - 2, serial) ^ Crc9Mask(rate));
}

bool CDmrDataAssembler::Block(const uint8_t *burst)
{
	uint8_t block[24];
	DecodeBlock(m_Msg.rate, burst, block);
	// Short data that wants a response comes in both kinds of blocks: numbered from a Hytera
	// radio (off the air, ok-dmrlib, test_burst.py), plain as RadioFoundry sends it. The first one tells
	if (DPF_DEFINED_SHORT == m_Msg.dpf && m_Msg.wantsAck && m_Data.empty())
		m_Msg.confirmed = IsNumbered(block, m_Msg.rate, m_Total);

	// of a confirmed block two bytes are its serial number and CRC-9
	const size_t head = m_Msg.confirmed ? 2 : 0;
	const size_t size = BlockSize(m_Msg.rate) - head;
	if (m_Data.empty())
	{
		// the first block: now the length is known
		if (m_Total * size < kCrcSize + m_Pad)
			return End(EDmrDataError::unsupported);
		if (m_Total * size - kCrcSize - m_Pad > kDmrMaxData)
			return End(EDmrDataError::tooLong);
		m_Data.resize(m_Total * size);
	}

	size_t place = m_Good;
	if (m_Msg.confirmed)
	{
		if (!IsNumbered(block, m_Msg.rate, m_Total))
		{
			m_Damaged++;
			return m_Good + m_Damaged >= m_Total && Finish();
		}
		place = block[0] >> 1;
		if (m_Have[place])
			return false;
	}
	std::copy(block + head, block + head + size, m_Data.begin() + place * size);
	m_Have[place] = true;
	m_Good++;
	return (m_Good + m_Damaged >= m_Total || m_Have[m_Total - 1]) && Finish();
}

bool CDmrDataAssembler::Finish()
{
	if (m_Good < m_Total)
		return End(m_Damaged ? EDmrDataError::crc : EDmrDataError::incomplete);
	const size_t body = m_Data.size() - kCrcSize;
	const uint8_t *p = m_Data.data() + body;
	const uint32_t crc = p[0] | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
	if (crc != DmrCrc32(m_Data.data(), body))
		return End(EDmrDataError::crc);
	m_Msg.data.assign(m_Data.begin(), m_Data.begin() + (body - m_Pad));
	return End(EDmrDataError::none);
}

////////////////////////////////////////////////////////////////////////////////////////
// A message to bursts

std::vector<SDmrBurst> EncodeDmrMessage(const SDmrMessage &msg, uint8_t colourCode, uint8_t preambles)
{
	uint8_t rate = msg.rate;
	if (0 == rate)
		rate = msg.confirmed ? DT_RATE_34 : DT_RATE_12;
	const size_t head = msg.confirmed ? 2 : 0;
	std::vector<SDmrBurst> bursts;
	if (0 == BlockSize(rate) || msg.data.empty() || msg.data.size() > kDmrMaxData || msg.src > 0xFFFFFF || msg.dst > 0xFFFFFF)
		return bursts;
	const size_t size = BlockSize(rate) - head;
	const size_t total = (msg.data.size() + kCrcSize + size - 1) / size;
	if (total > kMaxBlocks)
		return bursts;

	auto data = msg.data;
	data.resize(total * size - kCrcSize);
	const size_t pad = data.size() - msg.data.size();
	const uint32_t crc = DmrCrc32(data.data(), data.size());
	for (int i = 0; i < 4; i++)
		data.push_back(uint8_t(crc >> (8 * i)));

	AddPreambles(bursts, msg, colourCode, preambles, 1 + total);
	uint8_t h[12] = {};
	h[0] = (msg.wantsAck ? 0x40 : 0) | (pad & 0x10) | (msg.confirmed ? DPF_CONFIRMED : DPF_UNCONFIRMED);
	h[1] = uint8_t(msg.sap << 4) | (pad & 0x0F);
	PutId(h + 2, msg.dst);
	PutId(h + 5, msg.src);
	h[8] = uint8_t(0x80 | total);					// the first try
	h[9] = msg.confirmed ? ((msg.ns & 7) << 4) | 8 : 0;	// 8: not a part of a longer packet
	bursts.push_back(ControlBurst(DT_DATA_HEADER, h, colourCode));

	for (size_t i = 0; i < total; i++)
	{
		uint8_t block[24];
		const uint8_t *p = data.data() + i * size;
		if (msg.confirmed)
		{
			const uint16_t crc9 = DmrCrc9(p, size, uint8_t(i)) ^ Crc9Mask(rate);
			block[0] = uint8_t(i << 1) | (crc9 >> 8);
			block[1] = uint8_t(crc9);
		}
		std::copy(p, p + size, block + head);
		bursts.push_back(Burst(rate, block, colourCode));
	}
	return bursts;
}

std::vector<SDmrBurst> EncodeDmrResponse(const SDmrMessage &received, uint8_t code, uint8_t colourCode, uint8_t preambles)
{
	SDmrMessage msg;
	msg.src = received.dst;
	msg.dst = received.src;
	std::vector<SDmrBurst> bursts;
	AddPreambles(bursts, msg, colourCode, preambles, 1);
	uint8_t h[12] = { DPF_RESPONSE, uint8_t(received.sap << 4) };
	PutId(h + 2, msg.dst);
	PutId(h + 5, msg.src);
	h[9] = (code & kDmrResponseMask) | (received.ns & 7);
	bursts.push_back(ControlBurst(DT_DATA_HEADER, h, colourCode));
	return bursts;
}
