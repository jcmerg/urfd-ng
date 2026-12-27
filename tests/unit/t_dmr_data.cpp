// t_dmr_data -- DMR packet data: bursts to a message and back (DmrData.h)
//
// The vectors marked RadioFoundry are from its tests/host/dmrDataTest.c, under this licence:
//
//   MIT License
//
//   Copyright (c) 2026 The RadioFoundry Authors (see AUTHORS)
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy
//   of this software and associated documentation files (the "Software"), to deal
//   in the Software without restriction, including without limitation the rights
//   to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
//   copies of the Software, and to permit persons to whom the Software is
//   furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in all
//   copies or substantial portions of the Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
//   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
//   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
//   AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
//   LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
//   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
//   SOFTWARE.

#include <algorithm>
#include <cstdlib>
#include "CRC.h"
#include "DmrData.h"
#include "check.h"
#include "dmr_bursts.h"

static std::vector<uint8_t> Bytes(size_t n)
{
	std::vector<uint8_t> v(n);
	for (auto &c : v)
		c = uint8_t(std::rand());
	return v;
}

static SDmrMessage Message(size_t length, uint8_t rate, bool confirmed)
{
	SDmrMessage m;
	m.src = 1234567;
	m.dst = 1234568;
	m.sap = 4;
	m.confirmed = m.wantsAck = confirmed;
	m.ns = confirmed ? 5 : 0;
	m.rate = rate;
	m.data = Bytes(length);
	return m;
}

// ten bytes of a header, its CRC added
static SDmrBurst Header(const std::string &hex)
{
	auto v = Hex(hex);
	v.resize(12);
	CCRC::addCCITT162(v.data(), 12);
	v[10] ^= 0xCC;
	v[11] ^= 0xCC;
	SDmrBurst b { HEADER, {} };
	CBPTC19696().encode(v.data(), b.data);
	return b;
}

static void Codes()
{
	// CRC-9 of confirmed rate 3/4 blocks as a radio sent them, its mask 0x1FF included: ok-dmrlib, test_crc9.py
	const struct { const char *data; uint8_t serial; uint16_t crc; } air[] = {
		{ "47004d00500054002e004a0047004100", 17, 459 }, { "2e00570047005400500044002e004a00", 16, 138 },
		{ "4a0047005400470050004d0047004a00", 15, 46 }, { "4a00470044002e00540047004a002e00", 1, 65 },
		{ "0100000101004d004d00470054002e00", 0, 409 } };
	for (const auto &v : air)
		CHECK((DmrCrc9(Hex(v.data).data(), 16, v.serial) ^ 0x1FF) == v.crc);
	// RadioFoundry, testCRC9
	uint8_t d[22];
	for (int i = 0; i < 22; i++)
		d[i] = uint8_t(i);
	CHECK(DmrCrc9(d, 10, 0) == 0x0FC && DmrCrc9(d, 10, 5) == 0x1C1 && DmrCrc9(d, 22, 3) == 0x142);

	// CRC-32, on air least significant byte first: ok-dmrlib, test_crc32.py
	const auto ip = Hex("45000038fb410000401125490c23380b0d0008fd0fa10fa10024276a0d1a22047fffffff694728710f0a522c2d82534e6c0048564770402b");
	CHECK(DmrCrc32(ip.data(), ip.size()) == 0x28656182);

	// trellis: ok-dmrlib, test_trellis.py
	const char *bits[][2] = {
		{ "0010100000101111111000101011010111010010111111110010001011100010011101100010111100111110110100100111001000101110111110100001001000100010011100101111101100101111001000101001011100100010111101110010",
		  "006200014100480019804a00200054004100" },
		{ "0010010011110110110100100011111111100010001101010010001000010010101011101101001001111111110100100110100011100010111100100001001011111010111000101111000001111000001000100100011100101111100001110010",
		  "02f24400590020004d004100520045004b00" },
		{ "0010001100100010001000100010001000100010101011000010110111110010001000100010001000100010000100001101011100100010001000100010001000100010101001000000100100100010001000100010001000100010001010100110",
		  "0538000000000000000000000000f486aed8" } };
	for (const auto &v : bits)
	{
		SDmrBurst b { RATE_34, {} };
		for (size_t i = 0; i < 196; i++)
			if ('1' == v[0][i])
				FlipPayloadBit(b, i);
		uint8_t block[18];
		SDmrBurst back { RATE_34, {} };
		const auto want = Hex(v[1]);
		DmrEncodeTrellis(want.data(), back.data);
		CHECK(!memcmp(back.data, b.data, 33));
		// clean, and with any one bit wrong
		for (size_t i = 0; i <= 196; i++)
		{
			SDmrBurst bad = b;
			if (i < 196)
				FlipPayloadBit(bad, i);
			DmrDecodeTrellis(bad.data, block);
			CHECK(!memcmp(block, want.data(), 18));
		}
	}
}

// a burst with its bytes swapped in pairs
static SDmrBurst OffAir(const char *hex, uint8_t dataType = HEADER)
{
	const auto v = Hex(hex);
	SDmrBurst b { dataType, {} };
	for (size_t i = 0; i < 33; i++)
		b.data[i] = v.at(i ^ 1);
	return b;
}

static void OffTheAir()
{
	// two responses as a repeater's link carried them: ok-dmrlib, test_burst.py
	CDmrDataAssembler a;
	CHECK(a.Add(HEADER, OffAir("0a391d32802bb93b9221c163bd1557ff5dd7d5f52d5c5211f0218729d34aaa06006d").data));
	CHECK(a.Error() == EDmrDataError::none && a.Get().IsResponse() && a.Get().Acknowledges(0) && a.Get().sap == 3);
	CHECK(a.Get().dst == 2308155 && a.Get().src == 2308195);
	CHECK(a.Add(HEADER, OffAir("0f39d932282ba139b224016ebd1557ff5dd7d5f5105c9a1132208b2d1b43aa0c006b").data));
	CHECK(a.Get().IsResponse() && a.Get().Acknowledges(0) && a.Get().sap == 10);
	// and what the second one answers, a whole message: short data in a numbered block at rate 3/4
	CHECK(Feed(a, { OffAir("3b3141203d2865701a3761f6bd1557ff5dd7d5f5185cde1de0314f24db13ba150021", HEADER),
	                OffAir("2f25b5e2b622e2f2d276e5320d9657ff5dd7dcf51fe3a1ef2f2202032df2207200e2", RATE_34) }));
	CHECK(a.Error() == EDmrDataError::none && a.Get().dpf == 13 && a.Get().wantsAck && a.Get().shortFormat == 1);
	CHECK(a.Get().data == Hex("0001410048004f004a00") && a.Get().dst == 2308195 && a.Get().src == 2308155);

	// ok-dmrlib, test_data_header.py
	CHECK(!a.Add(HEADER, FromBlock(HEADER, "434e2337fe2337fc84781bd1").data));
	CHECK(a.Get().confirmed && a.Get().wantsAck && a.Get().sap == 4 && a.Get().ns == 7 && a.Get().dst == 2308094);
	CHECK(!a.Add(HEADER, FromBlock(HEADER, "4da123386323383b05005757").data));
	CHECK(a.Get().dpf == 13 && !a.Get().confirmed && a.Get().wantsAck && a.Get().sap == 10 && a.Get().shortFormat == 1);
	CHECK(a.Add(HEADER, FromBlock(HEADER, "01402337fc2337fe000ff83a").data));
	CHECK(a.Get().IsResponse() && a.Get().response == (kDmrAck | 7) && a.Get().Acknowledges(7) && !a.Get().Acknowledges(6));
}

// packets computed apart from this code
static void ReferencePackets()
{
	// RadioFoundry, testConfirmedTx: "ODR" with a compressed header, confirmed at rate 1/2
	SDmrMessage m;
	m.src = 10005;
	m.dst = 100;
	m.sap = 3;
	m.confirmed = m.wantsAck = true;
	m.ns = 5;
	m.rate = RATE_12;
	m.data = Hex("00010001014f4452");
	const std::vector<SDmrBurst> packet = {
		FromBlock(HEADER, "433800006400271582581c55"),
		FromBlock(RATE_12, "01ef00010001014f44520000"),
		FromBlock(RATE_12, "03fb000000000000a4625e72") };
	CDmrDataAssembler a;
	CHECK(Feed(a, packet));
	CHECK(a.Error() == EDmrDataError::none && a.Get().data == m.data && a.Get().sap == 3 && a.Get().ns == 5);
	const auto own = EncodeDmrMessage(m, 1, 0);
	CHECK(own.size() == packet.size());
	for (size_t i = 0; i < own.size() && i < packet.size(); i++)
		CHECK(own[i].dataType == packet[i].dataType && Payload(own[i]) == Payload(packet[i]));

	// RadioFoundry, testConfirmedTx: a selective acknowledgement that asks for block 1
	CHECK(Feed(a, { FromBlock(HEADER, "0130002715000064018533f4"), FromBlock(RATE_12, "fdffffffffffffff00b6ae30") }));
	CHECK(a.Error() == EDmrDataError::none && a.Get().IsResponse() && !a.Get().Acknowledges(5));
	CHECK((a.Get().response & kDmrResponseMask) == kDmrAckSelective && a.Get().data == Hex("fdffffffffffffff"));

	// RadioFoundry, testResponseRate34Rejected: the blocks of a response are rate 1/2
	SDmrBurst b { RATE_34, {} };
	DmrEncodeTrellis(Hex("ffffffffffffffffffffffffffff4354ba48").data(), b.data);
	CHECK(!Feed(a, { FromBlock(HEADER, "01400102030405060180cf25"), b }));
	CHECK(a.Error() == EDmrDataError::incomplete);

	// a response of 1234568 to packet 5, from an encoder that is not urfd's
	SDmrMessage received;
	received.src = 1234567;
	received.dst = 1234568;
	received.sap = 4;
	received.ns = 5;
	const auto response = EncodeDmrResponse(received, kDmrAck, 1, 0);
	CHECK(response.size() == 1 && Payload(response[0]) == "123f06075008908894f2892319479a985774a018e5e8436230");
	CHECK(Feed(a, response) && a.Get().Acknowledges(5) && a.Get().src == 1234568 && a.Get().dst == 1234567 && a.Get().sap == 4);
	const auto nack = EncodeDmrResponse(received, kDmrNackCrc, 1, 3);
	CHECK(nack.size() == 4 && Feed(a, nack) && a.Get().response == (kDmrNackCrc | 5));
}

static void Preambles()
{
	const auto m = Message(20, 0, false);
	const auto bursts = EncodeDmrMessage(m, 7, 16);
	CHECK(bursts.size() == 16 + 1 + 2);
	for (size_t i = 0; i < 16; i++)
	{
		uint8_t block[12];
		CHECK(bursts[i].dataType == CSBK);
		CBPTC19696().decode(bursts[i].data, block);
		// what follows it is counted down (ETSI TS 102 361-2, 7.1.2.5)
		const uint8_t want[10] = { 0xBD, 0, 0x80, uint8_t(18 - i), 0x12, 0xD6, 0x88, 0x12, 0xD6, 0x87 };
		CHECK(!memcmp(block, want, 10));
		block[10] ^= 0xA5;
		block[11] ^= 0xA5;
		CHECK(CCRC::checkCCITT162(block, 12));
	}
	// sync and slot type as in a header off the air, colour code 5 (ok-dmrlib, test_burst.py)
	const auto air = OffAir("0a391d32802bb93b9221c163bd1557ff5dd7d5f52d5c5211f0218729d34aaa06006d");
	const auto header = EncodeDmrMessage(m, 5, 0).at(0);
	CHECK((header.data[12] & 0x3F) == (air.data[12] & 0x3F) && (header.data[20] & 0xFC) == (air.data[20] & 0xFC));
	CHECK(!memcmp(header.data + 13, air.data + 13, 7));

	CHECK(EncodeDmrMessage(m, 1, 255).size() == 258);
}

static void RoundTrips()
{
	for (const uint8_t rate : { RATE_12, RATE_34, RATE_1 })
		for (const bool confirmed : { false, true })
			for (size_t length = 1; length <= 200; length++)
			{
				const auto m = Message(length, rate, confirmed);
				const auto bursts = EncodeDmrMessage(m, 1, 2);
				CDmrDataAssembler a;
				CHECK(Feed(a, bursts));
				const auto &r = a.Get();
				CHECK(a.Error() == EDmrDataError::none && r.data == m.data);
				CHECK(r.src == m.src && r.dst == m.dst && r.sap == m.sap && r.confirmed == confirmed);
				CHECK(r.wantsAck == confirmed && r.ns == m.ns && r.rate == rate && !r.IsResponse());
			}
	// the rates radios take
	CHECK(EncodeDmrMessage(Message(9, 0, true), 1, 0).at(1).dataType == RATE_34);
	CHECK(EncodeDmrMessage(Message(9, 0, false), 1, 0).at(1).dataType == RATE_12);
}

static void Limits()
{
	for (const auto rate : { RATE_12, RATE_34, RATE_1 })
		for (const bool confirmed : { false, true })
		{
			const size_t per = (RATE_12 == rate ? 12 : RATE_34 == rate ? 18 : 24) - (confirmed ? 2 : 0);
			const size_t most = std::min(kDmrMaxData, 127 * per - 4);
			auto m = Message(most, rate, confirmed);
			CDmrDataAssembler a;
			CHECK(Feed(a, EncodeDmrMessage(m, 1, 0)) && a.Error() == EDmrDataError::none && a.Get().data == m.data);
			m.data.push_back(0);
			CHECK(EncodeDmrMessage(m, 1, 0).empty());
		}
	for (const uint32_t id : { 0u, 1u, 0xFFFFFFu })
	{
		auto m = Message(5, 0, true);
		m.src = id;
		m.dst = 0xFFFFFF - id;
		m.sap = 15;
		m.ns = 7;
		CDmrDataAssembler a;
		CHECK(Feed(a, EncodeDmrMessage(m, 15, 0)) && a.Get().sap == 15 && a.Get().src == id && a.Get().dst == 0xFFFFFF - id && a.Get().ns == 7);
	}
	auto m = Message(5, 0, true);
	m.src = 0x1000000;
	CHECK(EncodeDmrMessage(m, 1, 0).empty());
	m = Message(5, 0, true);
	m.dst = 0x1000000;
	CHECK(EncodeDmrMessage(m, 1, 0).empty());
	CHECK(EncodeDmrMessage(Message(0, 0, true), 1, 0).empty());
	CHECK(EncodeDmrMessage(Message(5, IDLE, true), 1, 0).empty());

	// the header's block count at its limits. 127 blocks at rate 1 are more than is read
	CDmrDataAssembler a;
	const uint8_t zero[33] = {};
	CHECK(a.Add(HEADER, Header("024012d68812d6878000").data) && a.Error() == EDmrDataError::unsupported);
	CHECK(!a.Add(HEADER, Header("024012d68812d687ff00").data));
	CHECK(a.Add(RATE_1, zero) && a.Error() == EDmrDataError::tooLong && a.Get().data.empty());
	CHECK(!a.Add(RATE_1, zero));
	// more padding than the one block holds
	CHECK(!a.Add(HEADER, Header("124f12d68812d6878100").data));
	CHECK(a.Add(RATE_12, zero) && a.Error() == EDmrDataError::unsupported);
}

static void Damage()
{
	for (const auto rate : { RATE_12, RATE_34, RATE_1 })
		for (const bool confirmed : { false, true })
		{
			const auto m = Message(70, rate, confirmed);
			const auto good = EncodeDmrMessage(m, 1, 0);
			// one wrong bit in each block: corrected, at rate 1, which has no error correction, found
			for (size_t bit = 0; bit < 196; bit++)
			{
				auto bad = good;
				for (size_t i = 1; i < bad.size(); i++)
					FlipPayloadBit(bad[i], bit);
				CDmrDataAssembler a;
				CHECK(Feed(a, bad));
				// bits 96 to 99 are not used at rate 1
				if (RATE_1 != rate || (bit >= 96 && bit < 100))
					CHECK(a.Error() == EDmrDataError::none && a.Get().data == m.data);
				else
					CHECK(a.Error() == EDmrDataError::crc && a.Get().data.empty() && a.Get().src == m.src);
			}
			// a block wrecked, or lost
			for (size_t i = 0; i < good.size(); i++)
			{
				auto bad = good;
				for (int k = 0; k < 12; k++)
					bad[i].data[k] ^= 0x5A;
				CDmrDataAssembler a;
				for (const auto &b : bad)
					a.Add(b.dataType, b.data);
				CHECK(a.Error() == EDmrDataError::crc && a.Get().data.empty());

				bad = good;
				bad.erase(bad.begin() + i);
				CDmrDataAssembler l;
				bool over = false;
				for (const auto &b : bad)
					over |= l.Add(b.dataType, b.data);
				CHECK(l.Error() == EDmrDataError::incomplete && l.Get().data.empty());
				// numbered blocks tell at the last one that one is missing
				CHECK(over == (confirmed && i > 0 && i + 1 < good.size()));
			}
			// the next message is not disturbed by what was left of one
			CDmrDataAssembler a;
			a.Add(good[0].dataType, good[0].data);
			a.Add(good[1].dataType, good[1].data);
			CHECK(Feed(a, good) && a.Error() == EDmrDataError::none && a.Get().data == m.data);
			// nothing behind the end counts
			CHECK(!a.Add(good[1].dataType, good[1].data) && a.Get().data == m.data);
		}

	// a numbered block that comes twice, and blocks of another rate in between
	const auto m = Message(70, RATE_34, true);
	auto bursts = EncodeDmrMessage(m, 1, 0);
	bursts.insert(bursts.begin() + 2, bursts[1]);
	bursts.insert(bursts.begin() + 3, FromBlock(RATE_12, "000102030405060708090a0b"));
	CDmrDataAssembler a;
	CHECK(Feed(a, bursts) && a.Error() == EDmrDataError::none && a.Get().data == m.data);

	// the resynchronize flag, and a cleared first try flag: no errors
	const auto once = Message(12, RATE_34, true);
	bursts = EncodeDmrMessage(once, 1, 0);
	CHECK(bursts.size() == 2);
	bursts[0] = Header("434012d68812d68701d8");
	CHECK(Feed(a, bursts) && a.Error() == EDmrDataError::none && a.Get().ns == 5 && a.Get().data == once.data);
}

static void NotRead()
{
	CDmrDataAssembler a;
	const auto refused = [&a](const char *header)
	{
		return a.Add(HEADER, Header(header).data) && a.Error() == EDmrDataError::unsupported && a.Get().data.empty();
	};
	CHECK(refused("824012d68812d6878200"));	// to a talkgroup
	CHECK(refused("004012d68812d6870200"));	// unified data transport
	CHECK(refused("0ea212d68812d6870100"));	// raw short data

	// a manufacturer's header behind the first one, announced by SAP 9 or not, ends the message
	// once. Its bytes are no stations
	const auto second = Header("4f101101000001020304");
	const uint8_t zero[33] = {};
	const auto stations = [&a] { return a.Get().src == 1234567 && a.Get().dst == 1234568 && a.Get().data.empty(); };
	CHECK(a.Add(HEADER, Header("439012d68812d6878308").data) && a.Error() == EDmrDataError::manufacturer && stations());
	CHECK(!a.Add(HEADER, second.data) && a.Error() == EDmrDataError::manufacturer && stations());
	CHECK(!a.Add(RATE_34, zero));
	CHECK(!a.Add(HEADER, Header("434012d68812d6878308").data));
	CHECK(a.Add(HEADER, second.data) && a.Error() == EDmrDataError::manufacturer && stations());
	CHECK(!a.Add(HEADER, second.data) && !a.Add(RATE_34, zero) && a.Error() == EDmrDataError::manufacturer && stations());
	// the first one lost
	CDmrDataAssembler alone;
	CHECK(!alone.Add(HEADER, second.data) && !alone.Add(RATE_34, zero));
	CHECK(alone.Error() == EDmrDataError::incomplete && 0 == alone.Get().src && 0 == alone.Get().dst);
	// blocks without a header, and what is no data
	CDmrDataAssembler b;
	for (const int type : { 0, 1, 2, 3, 4, 5, 7, 8, 9, 10, 11, 255 })
		CHECK(!b.Add(uint8_t(type), zero) && b.Error() == EDmrDataError::incomplete);
}

static void Random()
{
	std::vector<std::vector<SDmrBurst>> messages;
	for (const auto rate : { RATE_12, RATE_34, RATE_1 })
		for (const bool confirmed : { false, true })
			messages.push_back(EncodeDmrMessage(Message(60, rate, confirmed), 1, 1));
	CDmrDataAssembler a;
	const uint8_t types[] = { CSBK, HEADER, RATE_12, RATE_34, RATE_1, IDLE };
	size_t ends = 0, whole = 0;
	for (int round = 0; round < 100000; round++)
	{
		SDmrBurst b;
		switch (std::rand() % 4)
		{
		case 0:		// noise
			b.dataType = types[std::rand() % 6];
			for (auto &c : b.data)
				c = uint8_t(std::rand());
			break;
		case 1:		// a header with a good CRC and anything in it
		{
			auto v = Bytes(12);
			if (std::rand() % 2)
			{
				const uint8_t formats[] = { 0x01, 0x02, 0x43, 0x4D };
				v[0] = formats[std::rand() % 4];
				v[8] = uint8_t(0x80 | (std::rand() % 8));
			}
			CCRC::addCCITT162(v.data(), 12);
			v[10] ^= 0xCC;
			v[11] ^= 0xCC;
			b.dataType = HEADER;
			memset(b.data, 0, sizeof(b.data));
			CBPTC19696().encode(v.data(), b.data);
			break;
		}
		default:	// a burst of a message, some bits wrong
			const auto &m = messages[std::rand() % messages.size()];
			b = m[std::rand() % m.size()];
			for (int k = std::rand() % 8; k > 0; k--)
				FlipPayloadBit(b, std::rand() % 196);
		}
		if (a.Add(b.dataType, b.data))
		{
			ends++;
			whole += EDmrDataError::none == a.Error();
			CHECK(a.Get().data.size() <= kDmrMaxData);
			CHECK(EDmrDataError::none == a.Error() || a.Get().data.empty());
		}
	}
	CHECK(ends > 1000 && whole > 0);
}

int main()
{
	std::srand(1);
	Codes();
	OffTheAir();
	ReferencePackets();
	Preambles();
	RoundTrips();
	Limits();
	Damage();
	NotRead();
	Random();
	if (g_Failures)
		return 1;
	std::printf("t_dmr_data ok\n");
	return 0;
}
