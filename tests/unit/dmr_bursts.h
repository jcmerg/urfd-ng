#pragma once

// dmr_bursts.h -- DMR data bursts for the unit tests, from bytes written down as hex

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "BPTC19696.h"
#include "DmrData.h"

enum : uint8_t { CSBK = 3, MBC = 4, HEADER = 6, RATE_12 = 7, RATE_34 = 8, IDLE = 9, RATE_1 = 10 };

inline std::vector<uint8_t> Hex(const std::string &hex)
{
	std::vector<uint8_t> v;
	for (size_t i = 0; i + 1 < hex.size(); i += 2)
		v.push_back(uint8_t(std::stoi(hex.substr(i, 2), nullptr, 16)));
	return v;
}

// place of payload bit i (0 to 195) in a burst: 98 before and 98 behind sync and slot type
inline size_t PayloadBit(size_t i) { return i < 98 ? i : i + 68; }

inline void FlipPayloadBit(SDmrBurst &b, size_t i)
{
	const size_t p = PayloadBit(i);
	b.data[p / 8] ^= 0x80 >> (p % 8);
}

// the payload of a burst, 196 bits in 25 bytes
inline SDmrBurst FromPayload(uint8_t dataType, const std::string &hex)
{
	const auto v = Hex(hex);
	SDmrBurst b { dataType, {} };
	for (size_t i = 0; i < 196; i++)
		if (v.at(i / 8) & (0x80 >> (i % 8)))
			FlipPayloadBit(b, i);
	return b;
}

inline std::string Payload(const SDmrBurst &b)
{
	uint8_t v[25] = {};
	for (size_t i = 0; i < 196; i++)
	{
		const size_t p = PayloadBit(i);
		if (b.data[p / 8] & (0x80 >> (p % 8)))
			v[i / 8] |= 0x80 >> (i % 8);
	}
	std::string hex;
	char s[3];
	for (const auto c : v)
	{
		std::snprintf(s, sizeof(s), "%02x", c);
		hex += s;
	}
	return hex;
}

// the 12 bytes of a header or rate 1/2 block
inline SDmrBurst FromBlock(uint8_t dataType, const std::string &hex)
{
	SDmrBurst b { dataType, {} };
	CBPTC19696().encode(Hex(hex).data(), b.data);
	return b;
}

// true when the last burst, and no other, ended a message
inline bool Feed(CDmrDataAssembler &a, const std::vector<SDmrBurst> &bursts)
{
	for (size_t i = 0; i < bursts.size(); i++)
		if (a.Add(bursts[i].dataType, bursts[i].data) != (i + 1 == bursts.size()))
			return false;
	return !bursts.empty();
}
