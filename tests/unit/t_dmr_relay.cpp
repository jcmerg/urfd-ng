// t_dmr_relay -- which data bursts of a private message may pass (DmrRelay.h)

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include "BPTC19696.h"
#include "CRC.h"
#include "DmrRelay.h"
#include "Golay2087.h"
#include "check.h"

enum { PI = 0, CSBK = 3, MBC = 4, MBC_CONT = 5, HEADER = 6, RATE_12 = 7, RATE_34 = 8, IDLE = 9, RATE_1 = 10 };

struct SBurst { uint8_t d[33]; };

static void SetSlotType(SBurst &b, uint8_t dataType)
{
	uint8_t st[3] = { uint8_t(0x10 | dataType), 0, 0 };
	CGolay2087::encode(st);
	b.d[12] = (b.d[12] & 0xC0) | (st[0] >> 2);
	b.d[13] = (b.d[13] & 0x0F) | ((st[0] << 6) & 0xC0) | ((st[1] >> 2) & 0x30);
	b.d[19] = (b.d[19] & 0xF0) | ((st[1] >> 2) & 0x0F);
	b.d[20] = (b.d[20] & 0x03) | ((st[1] << 6) & 0xC0) | ((st[2] >> 2) & 0x3C);
}

static SBurst Coded(const uint8_t *block, uint8_t dataType)
{
	SBurst b;
	memset(b.d, 0, sizeof(b.d));
	CBPTC19696().encode(block, b.d);
	SetSlotType(b, dataType);
	return b;
}

// ten bytes with their CRC and the mask of the type (ETSI TS 102 361-1, table B.21)
static SBurst Control(std::initializer_list<uint8_t> bytes, uint8_t dataType)
{
	uint8_t block[12] = {};
	std::copy(bytes.begin(), bytes.end(), block);
	CCRC::addCCITT162(block, 12);
	const uint8_t mask = dataType == CSBK ? 0xA5 : 0xCC;
	block[10] ^= mask;
	block[11] ^= mask;
	return Coded(block, dataType);
}

static bool Passes(const SBurst &b, uint8_t dataType, const char *reason = "", SDataBurst *info = nullptr)
{
	std::string why;
	const bool ok = RelayedData(b.d, dataType, why, info);
	if (why != reason)
		std::printf("reason \"%s\", expected \"%s\"\n", why.c_str(), reason);
	return ok && why == reason;
}

static bool Refused(const SBurst &b, uint8_t dataType, const char *reason)
{
	std::string why;
	const bool ok = RelayedData(b.d, dataType, why);
	if (why != reason)
		std::printf("reason \"%s\", expected \"%s\"\n", why.c_str(), reason);
	return !ok && why == reason;
}

static const char CONTROL[] = "a control block that is not carried", DAMAGED[] = "damaged", GROUP[] = "addressed to a talkgroup";

// 1234567 to 1234568
static SBurst Csbk(uint8_t opcode, uint8_t fid, uint8_t flags = 0x80)
{
	return Control({ uint8_t(0x80 | opcode), fid, flags, 5, 0x12, 0xD6, 0x88, 0x12, 0xD6, 0x87 }, CSBK);
}

static void Preamble()
{
	SDataBurst info;
	CHECK(Passes(Csbk(0x3D, 0), CSBK, "", &info));
	CHECK(info.kind == EDataBurst::preamble && info.dst == 1234568 && !info.response);
	CHECK(Refused(Csbk(0x3D, 0, 0xC0), CSBK, GROUP));
	// one as a radio sent it: ok-dmrlib, test_csbk.py
	const uint8_t real[12] = { 0xBD, 0x00, 0xC0, 0x06, 0x00, 0x00, 0x01, 0x00, 0x00, 0xCA, 0x3F, 0x08 };
	CHECK(Refused(Coded(real, CSBK), CSBK, GROUP));
}

static void OtherControlBlocks()
{
	for (const int opcode : { 0x04, 0x05, 0x07, 0x24, 0x26, 0x38, 0x3E })
		CHECK(Refused(Csbk(uint8_t(opcode), 0), CSBK, CONTROL));
	for (const int fid : { 0x10, 0x68 })
		for (int opcode = 0; opcode < 0x40; opcode++)
			CHECK(Refused(Csbk(uint8_t(opcode), uint8_t(fid)), CSBK, CONTROL));
	CHECK(Refused(Csbk(0x3D, 0), MBC, CONTROL));
	CHECK(Refused(Csbk(0x3D, 0), MBC_CONT, CONTROL));
	CHECK(Refused(Csbk(0x3D, 0), IDLE, CONTROL));
	CHECK(Refused(Csbk(0x3D, 0), PI, CONTROL));
}

static void Damaged()
{
	uint8_t block[12] = { 0xBD, 0, 0x80, 5, 0x12, 0xD6, 0x88, 0x12, 0xD6, 0x87, 0, 0 };
	CHECK(Refused(Coded(block, CSBK), CSBK, DAMAGED));
	// one wrong bit is corrected, a wrecked burst is not
	auto b = Csbk(0x3D, 0);
	b.d[3] ^= 0x10;
	CHECK(Passes(b, CSBK));
	for (int i = 0; i < 12; i++)
		b.d[i] ^= 0x5A;
	std::string why;
	CHECK(!RelayedData(b.d, CSBK, why));
	uint8_t header[12] = { 0x02, 0x40, 0x12, 0xD6, 0x88, 0x12, 0xD6, 0x87, 0x82, 0, 0, 0 };
	CHECK(Refused(Coded(header, HEADER), HEADER, DAMAGED));
}

// the packet calls it a block of a message, the burst itself is a control block
static void DisguisedControlBlock()
{
	const auto disable = Csbk(0x24, 0x10);
	CHECK(Refused(disable, RATE_12, DAMAGED));
	CHECK(Refused(disable, HEADER, DAMAGED));
}

static void Headers()
{
	// ok-dmrlib, test_data_header.py: as radios sent them
	const struct { uint8_t block[12]; uint32_t dst; bool response; } real[] = {
		{ { 0x02, 0x3A, 0x23, 0x37, 0xFC, 0x23, 0x37, 0xFE, 0x82, 0x00, 0x81, 0xA3 }, 2308092, false },	// unconfirmed
		{ { 0x01, 0x40, 0x23, 0x37, 0xFC, 0x23, 0x37, 0xFE, 0x00, 0x0F, 0xF8, 0x3A }, 2308092, true },	// response
		{ { 0x43, 0x4E, 0x23, 0x37, 0xFE, 0x23, 0x37, 0xFC, 0x84, 0x78, 0x1B, 0xD1 }, 2308094, false },	// confirmed
		{ { 0x4D, 0xA1, 0x23, 0x38, 0x63, 0x23, 0x38, 0x3B, 0x05, 0x00, 0x57, 0x57 }, 2308195, false },	// defined short data
	};
	for (const auto &h : real)
	{
		SDataBurst info;
		CHECK(Passes(Coded(h.block, HEADER), HEADER, "", &info));
		CHECK(info.kind == EDataBurst::header && info.dst == h.dst && info.response == h.response && !info.secondFollows);
	}
	// SAP 9 announces a second header, in a response it is the SAP of the message it answers
	SDataBurst info;
	CHECK(Passes(Control({ 0x02, 0x90, 0x12, 0xD6, 0x88, 0x12, 0xD6, 0x87, 0x82, 0 }, HEADER), HEADER, "", &info));
	CHECK(info.kind == EDataBurst::header && info.secondFollows);
	CHECK(Passes(Control({ 0x01, 0x90, 0x12, 0xD6, 0x88, 0x12, 0xD6, 0x87, 0x00, 0x08 }, HEADER), HEADER, "", &info));
	CHECK(info.response && !info.secondFollows);
	CHECK(Refused(Control({ 0x82, 0x40, 0x12, 0xD6, 0x88, 0x12, 0xD6, 0x87, 0x82, 0 }, HEADER), HEADER, GROUP));
}

static void SecondHeaders()
{
	// Hytera's as DSD-FME's dmr_block.c quotes it off the air, its CRC included
	const uint8_t hytera[12] = { 0x3F, 0x68, 0x01, 0x01, 0, 0, 0, 0, 0, 0, 0xE6, 0x71 };
	CHECK(Refused(Coded(hytera, HEADER), HEADER, "encrypted"));
	CHECK(Refused(Control({ 0x4F, 0x10, 0x11, 1, 0, 0, 1, 2, 3, 4 }, HEADER), HEADER, "encrypted"));	// Motorola
	CHECK(Refused(Control({ 0x4F, 0x77, 0x01 }, HEADER), HEADER, "encrypted"));	// Vertex Standard
	// Motorola's other second header (network interface service), which is no encryption
	SDataBurst info;
	CHECK(Passes(Control({ 0x1F, 0x10, 0x02 }, HEADER), HEADER, "", &info));
	CHECK(info.kind == EDataBurst::second && info.dst == 0);
	CHECK(Refused(Control({ 0x1F, 0x08, 0x02 }, HEADER), HEADER, "a second header of an unknown manufacturer"));
	CHECK(Refused(Control({ 0x1F, 0x00 }, HEADER), HEADER, "a second header of an unknown manufacturer"));
}

static void Blocks()
{
	uint8_t block[12] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
	for (const int dt : { RATE_12, RATE_34, RATE_1 })
	{
		SDataBurst info;
		CHECK(Passes(Coded(block, uint8_t(dt)), uint8_t(dt), "", &info));
		CHECK(info.kind == EDataBurst::block && info.dst == 0 && !info.response);
	}
}

int main()
{
	Preamble();
	OtherControlBlocks();
	Damaged();
	DisguisedControlBlock();
	Headers();
	SecondHeaders();
	Blocks();
	if (g_Failures)
		return 1;
	std::printf("t_dmr_relay ok\n");
	return 0;
}
