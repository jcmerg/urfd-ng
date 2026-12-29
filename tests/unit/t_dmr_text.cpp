// t_dmr_text -- the text messages in DMR packet data (DmrText.h)
//
// The vectors marked RadioFoundry are from its tests/host/dmrDataTest.c and dmrDataChainTest.c,
// under this licence:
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
#include "DmrText.h"
#include "check.h"
#include "dmr_bursts.h"

static const char GRUSS[] = "Gr\xC3\xBC\xC3\x9F" "e \xF0\x9F\x98\x80";	// umlauts and an emoji

// a received message: IP packet data (SAP 4) or with a compressed header (SAP 3)
static SDmrMessage Packet(uint8_t sap, const std::vector<uint8_t> &data)
{
	SDmrMessage m;
	m.src = 1234567;
	m.dst = 1234568;
	m.sap = sap;
	m.dpf = 3;
	m.confirmed = m.wantsAck = true;
	m.data = data;
	return m;
}

// UDP user data behind the compressed header of a port with an index
static SDmrMessage Compressed(uint8_t index, const std::vector<uint8_t> &payload)
{
	std::vector<uint8_t> v = { 0, 1, 0, index, index };
	v.insert(v.end(), payload.begin(), payload.end());
	return Packet(3, v);
}

static SDmrMessage ShortData(uint8_t format, const std::vector<uint8_t> &data, uint8_t padBits = 0)
{
	auto m = Packet(10, data);
	m.confirmed = false;
	m.dpf = 13;
	m.shortFormat = format;
	m.padBits = padBits;
	return m;
}

static bool Is(const SDmrMessage &m, EDmrTextFormat format, const std::string &utf8)
{
	SDmrText t;
	const auto f = DecodeDmrText(m, t);
	if (f != format || t.utf8 != utf8)
		std::printf("format %d \"%s\", expected %d \"%s\"\n", int(f), t.utf8.c_str(), int(format), utf8.c_str());
	return f == format && t.utf8 == utf8;
}

static bool Unknown(const SDmrMessage &m, uint16_t port = 0)
{
	SDmrText t;
	return DecodeDmrText(m, t) == EDmrTextFormat::unknown && t.port == port && t.utf8.empty() && !t.isAck && !t.wantsAck;
}

static const auto standard = EDmrTextFormat::standard, motorola = EDmrTextFormat::motorola, hytera = EDmrTextFormat::hytera;

static void Tms()
{
	SDmrText t;
	// off the air, with an address: ok-dmrlib, test_tms.py
	const auto ahoj = Hex("000de001019544610068006f006a00");
	CHECK(DecodeDmrText(Compressed(98, ahoj), t) == motorola);
	CHECK(t.utf8 == "ahoj" && !t.isAck && t.wantsAck && t.number == 85 && t.port == 4007);
	// RadioFoundry, testReferenceVectors: BrandMeister's text, CR LF in front
	CHECK(DecodeDmrText(Compressed(98, Hex("000ee0009e640d000a00570058002000")), t) == motorola);
	CHECK(t.utf8 == "WX " && !t.isAck && t.wantsAck && t.number == 126);
	// no acknowledgement wanted
	CHECK(DecodeDmrText(Compressed(98, Hex("0006a00081044100")), t) == motorola);
	CHECK(t.utf8 == "A" && !t.wantsAck && t.number == 1);
	// an empty text is one
	CHECK(DecodeDmrText(Compressed(98, Hex("0004e0008104")), t) == motorola && t.utf8.empty() && t.wantsAck && !t.isAck);

	// acknowledgements off the air: ok-dmrlib, test_tms.py and test_udp_ipv4_compressed_header.py; RadioFoundry, testReferenceVectors
	const struct { const char *data; uint8_t number; } acks[] = {
		{ "00049f009520", 53 }, { "0003bf0007", 7 }, { "0003bf000a", 10 }, { "0004bf009e60", 126 } };
	for (const auto &a : acks)
	{
		CHECK(DecodeDmrText(Compressed(98, Hex(a.data)), t) == motorola);
		CHECK(t.isAck && t.number == a.number && t.utf8.empty() && !t.wantsAck);
	}

	// service availability and its acknowledgement (ok-dmrlib, test_tms.py) are neither
	CHECK(Unknown(Compressed(98, Hex("0003d00001")), 4007));
	CHECK(Unknown(Compressed(98, Hex("00021f00")), 4007));
	// cut short, an address longer than the message, another encoding than UTF-16
	for (const char *hex : { "", "00", "0002e0", "000ee0008104410042", "0006e09081044100", "0006e00081054100", "0002e000" })
		CHECK(Unknown(Compressed(98, Hex(hex)), 4007));
}

static void Standard()
{
	// ETSI TS 102 361-3, 5.7.1: UTF-16BE; a byte order mark is honoured
	CHECK(Is(Compressed(1, Hex("0047007200fc00df00650020d83dde00")), standard, GRUSS));
	CHECK(Is(Compressed(1, Hex("feff00410042")), standard, "AB"));
	CHECK(Is(Compressed(1, Hex("fffe41004200")), standard, "AB"));
	CHECK(Is(Compressed(1, Hex("20ac00000041")), standard, "\xE2\x82\xAC"));
	// 00 0d 00 0a in front and the text the other way round, with or without a zero behind it
	CHECK(Is(Compressed(1, Hex("000d000a4700fc0020003dd800de")), standard, "G\xC3\xBC \xF0\x9F\x98\x80"));
	CHECK(Is(Compressed(1, Hex("000d000a410042000000")), standard, "AB"));
	CHECK(Is(Compressed(1, Hex("000d000a1f04400438043204350442042000")), standard,
	         "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82 "));
	// the same in front of a text as the standard has it
	CHECK(Is(Compressed(1, Hex("000d000a004100420043")), standard, "ABC"));
	CHECK(Is(Compressed(1, Hex("000d000a")), standard, ""));
	// both ways without a character of ASCII
	CHECK(Is(Compressed(1, Hex("000d000a3dd800de")), standard, "\xF0\x9F\x98\x80"));
	CHECK(Is(Compressed(1, Hex("000d000ad83dde00")), standard, "\xF0\x9F\x98\x80"));
	CHECK(Is(Compressed(1, Hex("000d000a004e8c4e094e")), standard, "\xE4\xB8\x80\xE4\xBA\x8C\xE4\xB8\x89"));
	// short ones: two of three characters with the same low byte, two of four
	CHECK(Is(Compressed(1, Hex("000d000a004e00527d59")), standard, "\xE4\xB8\x80\xE5\x88\x80\xE5\xA5\xBD"));
	CHECK(Is(Compressed(1, Hex("000d000a604f7d5917540100")), standard, "\xE4\xBD\xA0\xE5\xA5\xBD\xE5\x90\x97\x01"));
	CHECK(Is(Compressed(1, Hex("000d000a604f7d59")), standard, "\xE4\xBD\xA0\xE5\xA5\xBD"));
	CHECK(Is(Compressed(1, Hex("000d000a041f04400438043204350442")), standard, "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82"));
	// halves of a surrogate pair, an odd byte at the end
	CHECK(Is(Compressed(1, Hex("d83d0041de00")), standard, "\xEF\xBF\xBD" "A\xEF\xBF\xBD"));
	CHECK(Is(Compressed(1, Hex("0041d83d")), standard, "A\xEF\xBF\xBD"));
	CHECK(Is(Compressed(1, Hex("004100")), standard, "A"));
}

static void DefinedShortData()
{
	// RadioFoundry, dmrDataChainTest.c, etsi_vec: "ETSI TXT 541", computed from the clauses of ETSI TS 102 361-1
	CDmrDataAssembler a;
	CHECK(Feed(a, { FromBlock(HEADER, "4da29888ff988fdd0d409113"), FromBlock(RATE_12, "455453492054585420353431"),
	                FromBlock(RATE_12, "00000000000000001e08348e") }));
	CHECK(a.Error() == EDmrDataError::none && a.Get().src == 9998301 && a.Get().dst == 9996543 && a.Get().wantsAck);
	CHECK(Is(a.Get(), standard, "ETSI TXT 541"));

	// RadioFoundry, dmrDataChainTest.c, test_etsi_text_formats
	CHECK(Is(ShortData(0x03, Hex("436166e9")), standard, "Caf\xC3\xA9"));
	CHECK(Is(ShortData(0x02, Hex("91a508"), 3), standard, "Hi!"));
	CHECK(Is(ShortData(0x14, Hex("004f004b20ac")), standard, "OK\xE2\x82\xAC"));
	CHECK(Is(ShortData(0x15, Hex("4f004b00")), standard, "OK"));
	CHECK(Is(ShortData(0x13, Hex("fffe62006f006d00")), standard, "bom"));
	CHECK(Is(ShortData(0x12, Hex("6ec3a9e282ac")), standard, "n\xC3\xA9\xE2\x82\xAC"));
	CHECK(Unknown(ShortData(0x00, Hex("436166e9"))));
	CHECK(Unknown(ShortData(0x01, Hex("436166e9"))));
	CHECK(Unknown(ShortData(0x16, Hex("436166e9"))));

	// 16 characters of 7 bits fill 14 bytes; other parts of ISO 8859 share ASCII; UTF-16 without a mark
	CHECK(Is(ShortData(0x02, Hex("83060c183060c183060c183060c1")), standard, "AAAAAAAAAAAAAAAA"));
	CHECK(Is(ShortData(0x11, Hex("41e942")), standard, "A\xEF\xBF\xBD" "B"));
	CHECK(Is(ShortData(0x13, Hex("00410042")), standard, "AB"));
	// broken UTF-8: a sequence cut, a stray byte, too long a form, a surrogate, beyond Unicode
	CHECK(Is(ShortData(0x12, Hex("41e282")), standard, "A\xEF\xBF\xBD"));
	CHECK(Is(ShortData(0x12, Hex("80410042")), standard, "\xEF\xBF\xBD" "A"));
	for (const char *hex : { "c081", "eda080", "f4908080", "ff" })
	{
		SDmrText t;
		CHECK(DecodeDmrText(ShortData(0x12, Hex(hex)), t) == standard && t.utf8.compare(0, 3, "\xEF\xBF\xBD") == 0);
	}
	CHECK(Is(ShortData(0x03, {}), standard, ""));
	// of another service it is no text
	auto m = ShortData(0x03, Hex("436166e9"));
	m.sap = 9;
	CHECK(Unknown(m));
}

// a datagram from 4100 to 4200, as a radio sends it (SAP 4)
static SDmrMessage Hdap(const std::vector<uint8_t> &user)
{
	auto v = Hex("4500000000010000401100000a12d6870a12d6881004106800000000");
	v[3] = uint8_t(28 + user.size());
	v[25] = uint8_t(8 + user.size());
	v.insert(v.end(), user.begin(), user.end());
	return Packet(4, v);
}

static void Hytera()
{
	// the samples of the OK-DMR project: a text and an acknowledgement
	const auto text = Hex("0980a10022000000010a01b2070a03640e4f004c004900560045005200200054004500530054007a03");
	const auto ack = Hex("0980a2000d000000010a01b2070a030000003103");
	SDmrText t;
	CHECK(DecodeDmrText(Hdap(text), t) == hytera);
	CHECK(t.utf8 == "OLIVER TEST" && t.wantsAck && !t.isAck && t.number == 1 && t.radioPort == 4100 && t.port == 4200);
	CHECK(DecodeDmrText(Hdap(ack), t) == hytera && t.isAck && !t.wantsAck && t.number == 1 && t.utf8.empty());
	// whatever the port
	CHECK(Is(Compressed(1, text), hytera, "OLIVER TEST") && Is(Compressed(98, text), hytera, "OLIVER TEST") && Is(Compressed(5, text), hytera, "OLIVER TEST"));

	const auto Changed = [&text](size_t at, uint8_t value) { auto v = text; v[at] = value; return Hdap(v); };
	const auto Summed = [](std::vector<uint8_t> v)
	{
		uint8_t sum = 0;
		for (size_t i = 1; i + 2 < v.size(); i++)
			sum += v[i];
		v[v.size() - 2] = uint8_t((sum ^ 0xFF) + 0x33);
		return v;
	};
	CHECK(Summed(text) == text && Summed(ack) == ack);
	// a wrong checksum, begin, end or length, another opcode
	CHECK(Unknown(Changed(20, 0x4D), 4200) && Unknown(Changed(39, 0x7B), 4200) && Unknown(Changed(0, 8), 4200) && Unknown(Changed(40, 4), 4200));
	auto bad = text;
	bad[4]--;
	CHECK(Unknown(Hdap(Summed(bad)), 4200));
	bad = text;
	bad[2] = 0xC1;
	CHECK(Unknown(Hdap(Summed(bad)), 4200));
	// cut anywhere
	for (size_t n = 0; n < text.size(); n++)
		CHECK(Unknown(Hdap(std::vector<uint8_t>(text.begin(), text.begin() + n)), 4200));
	// no acknowledgement wanted
	bad = text;
	bad[1] = 0;
	CHECK(DecodeDmrText(Hdap(Summed(bad)), t) == hytera && !t.wantsAck && t.utf8 == "OLIVER TEST");
	// an option field of three bytes behind the text, and one longer than the message
	const auto option = Hex("09c0a100150003" "12345678" "0a01b207" "0a03640e" "48006900" "aabbcc" "0003");
	CHECK(DecodeDmrText(Hdap(Summed(option)), t) == hytera && t.utf8 == "Hi" && t.wantsAck && t.number == 0x12345678);
	bad = option;
	bad[6] = 8;
	CHECK(Unknown(Hdap(Summed(bad)), 4200));

	// ours, back to the ports of the radio's text
	SDmrMessage m;
	CHECK(EncodeDmrText({ hytera, 4100, 4200 }, GRUSS, 1234567, 1234568, 0x1255, m));
	CHECK(m.ns == 5 && m.confirmed && m.wantsAck && m.sap == 4);
	CHECK(DecodeDmrText(m, t) == hytera && t.utf8 == GRUSS && t.wantsAck && t.number == 0x1255 && t.radioPort == 4200 && t.port == 4100);
	CHECK(std::vector<uint8_t>(m.data.begin() + 28, m.data.begin() + 45) == Hex("0980a1001c000012550a12d6880a12d687"));
	SDmrMessage received = Hdap(text);
	CHECK(DecodeDmrText(received, t) == hytera);
	t.number = 0x12345678;
	EncodeTextAck(hytera, received, t, 7, m);
	CHECK(m.src == received.dst && m.dst == received.src && m.confirmed);
	CHECK(DecodeDmrText(m, t) == hytera && t.isAck && t.number == 0x12345678 && t.radioPort == 4200 && t.port == 4100);
	CHECK(std::vector<uint8_t>(m.data.begin() + 28, m.data.begin() + 46) == Hex("0980a2000d123456780a12d6870a12d68800"));
	// ports that were not known
	CHECK(EncodeDmrText({ hytera, 0, 4200 }, "x", 1, 2, 1, m) && DecodeDmrText(m, t) == hytera && t.radioPort == 4200 && t.port == 4200);
	CHECK(EncodeDmrText(hytera, "x", 1, 2, 1, m) && DecodeDmrText(m, t) == hytera && t.radioPort == 5016 && t.port == 5016);
	CHECK(std::string(DmrFormatName(hytera)) == "hytera" && std::string(DmrFormatName(standard)) == "standard");
}

static void Headers()
{
	// the ports of a compressed header: RadioFoundry, testSap3, and dmr-data.md 11.1. Both written out
	CHECK(Unknown(Packet(3, Hex("1234000000c35000a1")), 161));
	CHECK(Unknown(Packet(3, Hex("00070002001770")), 6000));
	CHECK(Is(Packet(3, Hex("00070000001388" "1398" "0041")), standard, "A"));		// 5000 to 5016
	CHECK(Is(Packet(3, Hex("00070001001398" "0041")), standard, "A"));			// index 1 to 5016
	CHECK(Is(Packet(3, Hex("0007000001" "1388" "0041")), standard, "A"));		// 5000 to index 1
	CHECK(Unknown(Packet(3, Hex("0007000505" "0041"))));	// an index nobody defined
	// the port ids an R7 sends for its location service and the registration there
	CHECK(Unknown(Compressed(0x5F, Hex("0b0722047fffffff38")), 4001));
	CHECK(Unknown(Compressed(0x61, Hex("000cf02007" "31323334303031" "0000")), 4005));
	CHECK(Unknown(Packet(3, Hex("0007008101" "0041"))));	// a reserved header format
	CHECK(Unknown(Packet(3, Hex("0007000181" "0041"))));
	for (const char *hex : { "", "00070001", "0007000000", "000700000013", "00070000001388", "0007000000138813", "00070001001" })
		CHECK(Unknown(Packet(3, Hex(hex))));

	// a position off the air (ok-dmrlib, test_crc32.py), and its header with faults
	const auto ip = Hex("45000038fb410000401125490c23380b0d0008fd0fa10fa10024276a0d1a22047fffffff694728710f0a522c2d82534e6c0048564770402b");
	CHECK(Unknown(Packet(4, ip), 4001));
	const struct { size_t at; uint8_t value; } faults[] = {
		{ 0, 0x65 }, { 0, 0x44 }, { 0, 0x4F }, { 3, 0x39 }, { 3, 0x1B }, { 6, 0x20 }, { 7, 0x01 }, { 9, 1 }, { 25, 0x25 }, { 25, 7 } };
	for (const auto &f : faults)
	{
		auto bad = ip;
		bad[f.at] = f.value;
		CHECK(Unknown(Packet(4, bad)));
	}
	for (size_t n = 0; n < ip.size(); n++)
		CHECK(Unknown(Packet(4, std::vector<uint8_t>(ip.begin(), ip.begin() + n))));

	// other services and responses are no text
	auto m = Compressed(1, Hex("0041"));
	m.sap = 5;
	CHECK(Unknown(m));
	m.sap = 3;
	m.dpf = 1;
	CHECK(Unknown(m));
	CHECK(Unknown(SDmrMessage()));
}

// whole messages from 1234567 to 1234568, made by an encoder that is not urfd's
struct SWhole
{
	const char *header;
	uint8_t rate;
	std::vector<const char *> blocks;
};

static std::vector<SDmrBurst> Bursts(const SWhole &w)
{
	std::vector<SDmrBurst> v = { FromPayload(HEADER, w.header) };
	for (const auto b : w.blocks)
		v.push_back(FromPayload(w.rate, b));
	return v;
}

static const SWhole tmsCrLf = { "1b8804775066940a82a6a0c34fc550d82154aa492849b22850", RATE_34, {
	"28327a2f4cf5b21227f223b7f1e2baf2ebd5aa82e5275bb940", "23f529125e272277f13c247b28d555027ff82ab9e2d7382220",
	"24ab22b442bb2d252ed2e812f86effe22b02f6022f44225b20", "2a2a2022227b3d2212b222d874a2dd22227be5f1642222cf00" } };
static const SWhole tmsHalf = { "1b1704b553b2961a86b2a8036485515815548209f048ab2f10", RATE_12, {
	"075240221210212b144442a4c48102810d6038a4c081212570", "6b9c2527918a10b30506a8a34a5768a8b2744a8929c930e0e0",
	"4c99a02b06b1b96d00d3f04f375c4f00010b2073e971ea6690", "2459d4148c2f0024f46042e0a4d01304bc207490a481fa5410",
	"2a4ad6032a244ac880ce53c102554d180654180a18844152f0", "7434896352fa92434cacc9ed111c1d302b499ce2a8851baf50" } };
static const SWhole tmsPlain = { "1bc10469512e97aa82a2a84b4dc541d83a74d249b8c8a32a20", RATE_34, {
	"2b32aa2f49f5b25227f223e7f2e2baf2ebd5ab82b52754b940", "20f52912b22722e7f13c292828d5550213fc26b9e2d7a02220",
	"2dac12f0122a2da53312e922116efa5df772d2072fe42af160", "20b222222235fdb122222215d4fe222222ce762f2222226e20" } };
static const SWhole tmsAck = { "1226062d532e96ba94329c0b24478cd8117490580ceb3b6cc0", RATE_34, {
	"2e32a52f4ff522d227622377f2327a22eb055b82352752b9e0", "21f5b912dd2522b7f13c203de705a502dd21f0b942d72a2820",
	"2a42222222eabde6222222d69e422222221261a2222222d540" } };
static const SWhole etsi = { "1b73043f50b2950886d2b8636d0501581a74ba0970c8a32b80", RATE_34, {
	"2d32fa2f43f5b29227f223f7f2e28af2ebd5a482652754b940", "23f52b32ede2a227f7f623e5db0559e712222bb9e4926f27b0",
	"2d42bbd6f2413d6812fef11e072b02fd4ec54c225b241f3040" } };
static const SWhole etsiUnconfirmed = { "5b2004c851be90f08012a8634fc55218257454086cc8332c70", RATE_12, {
	"04cab10d12c4038442c04be11242114822102a216075308620", "4a9447149184915e198b13072bd59c942325ac090d48326260",
	"043a436a04e01de04902a52a0958081d4f22a065c092912740", "0e933ee41dc56650bc640d018f0739acbd64206b6016c00f10" } };

// as a Hytera radio set to the DMR standard sends a short text: compressed header, one block at rate 3/4
static const SWhole etsiOneBlock = { "1b910431521b96688752ba03411500f83114ca496848ab2d80", RATE_34, {
	"2622e2bdd2f2e27222d26e1cbefe2e12fe55d92adadb2a2bc0" } };

static bool SameBursts(const SDmrMessage &m, const SWhole &w)
{
	const auto own = EncodeDmrMessage(m, 1, 0), want = Bursts(w);
	if (own.size() != want.size())
		return false;
	for (size_t i = 0; i < own.size(); i++)
		if (own[i].dataType != want[i].dataType || Payload(own[i]) != Payload(want[i]))
			return false;
	return true;
}

static void WholeMessages()
{
	SDmrText t;
	CDmrDataAssembler a;
	for (const auto *w : { &tmsCrLf, &tmsHalf, &tmsPlain })
	{
		CHECK(Feed(a, Bursts(*w)) && a.Error() == EDmrDataError::none && a.Get().ns == 5 && a.Get().confirmed);
		CHECK(DecodeDmrText(a.Get(), t) == motorola && t.utf8 == GRUSS && t.wantsAck && t.number == 85 && t.port == 4007);
	}
	for (const auto *w : { &etsi, &etsiUnconfirmed })
	{
		CHECK(Feed(a, Bursts(*w)) && a.Error() == EDmrDataError::none && a.Get().wantsAck == (w == &etsi));
		CHECK(DecodeDmrText(a.Get(), t) == standard && t.utf8 == GRUSS && !t.wantsAck && !t.isAck && t.port == 5016);
	}
	CHECK(Feed(a, Bursts(etsiOneBlock)) && a.Error() == EDmrDataError::none && a.Get().confirmed && a.Get().sap == 3);
	CHECK(DecodeDmrText(a.Get(), t) == standard && t.utf8 == "Ok!" && t.radioPort == 5016 && t.port == 5016);
	CHECK(Feed(a, Bursts(tmsAck)) && DecodeDmrText(a.Get(), t) == motorola && t.isAck && t.number == 126);
	CHECK(a.Get().src == 1234568 && a.Get().dst == 1234567);

	// ours are the same, bit for bit
	SDmrMessage m;
	CHECK(EncodeDmrText(motorola, GRUSS, 1234567, 1234568, 0x1255, m));
	CHECK(m.ns == 5 && m.confirmed && m.wantsAck && SameBursts(m, tmsPlain));
	CHECK(EncodeDmrText(standard, GRUSS, 1234567, 1234568, 0x1255, m) && SameBursts(m, etsi));
	SDmrMessage received;
	received.src = 1234567;
	received.dst = 1234568;
	SDmrText text;
	text.number = 126;
	EncodeTextAck(motorola, received, text, 0x1256, m);
	CHECK(m.ns == 6 && m.confirmed && m.wantsAck && SameBursts(m, tmsAck));
	// numbers up to 31 take one byte
	for (uint32_t number = 0; number < 128; number++)
	{
		text.number = uint8_t(number);
		EncodeTextAck(motorola, received, text, 1, m);
		CHECK(m.data.size() == 28u + (number > 31 ? 6 : 5));
		CHECK(DecodeDmrText(m, t) == motorola && t.isAck && t.number == number);
	}
}

static void RoundTrips()
{
	std::string longest, emojis;
	for (size_t i = 0; i < kDmrTextUnits; i++)
		longest += "\xC3\xBC";
	for (size_t i = 0; i < kDmrTextUnits / 2; i++)
		emojis += "\xF0\x9F\x98\x80";
	for (const auto format : { standard, motorola, hytera })
	{
		SDmrMessage m;
		SDmrText t;
		for (const auto &text : { std::string("x"), std::string(GRUSS), longest, emojis })
			for (const uint16_t number : { 0, 31, 32, 127, 128, 65535 })
			{
				CHECK(EncodeDmrText(format, text, 1234567, 1234568, number, m));
				CDmrDataAssembler a;
				CHECK(Feed(a, EncodeDmrMessage(m, 1, 16)) && a.Error() == EDmrDataError::none);
				CHECK(DecodeDmrText(a.Get(), t) == format && t.utf8 == text);
				CHECK(t.wantsAck == (format != standard) && a.Get().ns == (number & 7));
				CHECK(format != motorola || t.number == (number & 127u));
			}
		CHECK(!EncodeDmrText(format, longest + "x", 1, 2, 0, m));
		CHECK(!EncodeDmrText(format, emojis + "x", 1, 2, 0, m));
		CHECK(!EncodeDmrText(format, "", 1, 2, 0, m));
		// broken UTF-8 is replaced
		CHECK(EncodeDmrText(format, "a\xFF" "b\xC3", 1, 2, 0, m) && DecodeDmrText(m, t) == format);
		CHECK(t.utf8 == "a\xEF\xBF\xBD" "b\xEF\xBF\xBD");
	}
	SDmrMessage m;
	CHECK(!EncodeDmrText(EDmrTextFormat::unknown, "x", 1, 2, 0, m));
}

// to a talkgroup: unconfirmed, nobody acknowledges it
static void Group()
{
	for (const auto format : { standard, motorola, hytera })
	{
		SDmrMessage m;
		SDmrText t;
		CHECK(EncodeDmrText(format, GRUSS, 1234567, 91, 5, m, true));
		CHECK(m.group && !m.confirmed && !m.wantsAck && 225 == m.data[16] && 91 == m.data[19]);
		const auto bursts = EncodeDmrMessage(m, 1, 2);
		CDmrDataAssembler a(true), single;
		CHECK(Feed(a, bursts) && a.Error() == EDmrDataError::none && a.Get().group && 91 == a.Get().dst && 1234567 == a.Get().src);
		CHECK(DecodeDmrText(a.Get(), t) == format && t.utf8 == GRUSS && !t.wantsAck && !t.isAck);
		Feed(single, bursts);
		CHECK(single.Error() != EDmrDataError::none);
		// one to a station is none for a talkgroup
		CHECK(EncodeDmrText(format, GRUSS, 1234567, 91, 5, m) && !m.group);
		CDmrDataAssembler b(true);
		Feed(b, EncodeDmrMessage(m, 1, 2));
		CHECK(b.Error() != EDmrDataError::none);
	}
}

static void Split()
{
	typedef std::vector<std::string> Parts;
	const std::string smile = "\xF0\x9F\x98\x80", ue = "\xC3\xBC";
	CHECK(SplitDmrText("", 10).empty());
	CHECK(SplitDmrText("0123456789", 10) == Parts({ "0123456789" }));
	// without a space, and one too far in front
	CHECK(SplitDmrText("0123456789abcdefghijk", 10) == Parts({ "0123456789", "abcdefghij", "k" }));
	CHECK(SplitDmrText("0 23456789a", 10) == Parts({ "0 23456789", "a" }));
	// behind a space near the limit, which stays: together the parts are the text
	CHECK(SplitDmrText("one two three", 10) == Parts({ "one two ", "three" }));
	CHECK(SplitDmrText("012345678 9", 10) == Parts({ "012345678 ", "9" }));
	// umlauts have one unit and two bytes, an emoji two units: it does not fit the last one
	CHECK(SplitDmrText(ue + ue + ue + ue + ue, 2) == Parts({ ue + ue, ue + ue, ue }));
	CHECK(SplitDmrText("012345678" + smile, 10) == Parts({ "012345678", smile }));
	CHECK(SplitDmrText("01234567" + smile + "x", 10) == Parts({ "01234567" + smile, "x" }));
	// no limit is too small to come to an end
	CHECK(SplitDmrText(smile + smile, 1) == Parts({ smile, smile }) && SplitDmrText("ab", 0) == Parts({ "a", "b" }));
	// every part of a long text can be sent
	std::string text;
	for (int i = 0; i < 100; i++)
		text += i % 7 ? ue + smile : "word ";
	std::string joined;
	SDmrMessage m;
	SDmrText t;
	for (const auto &part : SplitDmrText(text, kDmrTextUnits))
	{
		CHECK(EncodeDmrText(motorola, part, 1, 2, 0, m) && DecodeDmrText(m, t) == motorola && t.utf8 == part);
		joined += part;
	}
	CHECK(joined == text);
}

static void Random()
{
	const auto ahoj = Hex("000de001019544610068006f006a00");
	size_t texts = 0;
	for (int round = 0; round < 100000; round++)
	{
		SDmrMessage m;
		SDmrText t;
		switch (std::rand() % 4)
		{
		case 0:
			m = Compressed(std::rand() % 2 ? 1 : 98, ahoj);
			break;
		case 1:
			EncodeDmrText(std::rand() % 2 ? standard : motorola, GRUSS, 1, 2, uint16_t(round), m);
			break;
		case 2:
			EncodeDmrText(hytera, GRUSS, 1, 2, uint16_t(round), m);
			break;
		default:
			const uint8_t saps[] = { 3, 4, 10 }, formats[] = { 2, 3, 13 };
			m.sap = saps[std::rand() % 3];
			m.dpf = formats[std::rand() % 3];
			m.shortFormat = uint8_t(std::rand() % 0x18);
			m.padBits = uint8_t(std::rand() % 8);
			m.data.resize(std::rand() % 80);
			for (auto &c : m.data)
				c = uint8_t(std::rand());
		}
		for (int k = std::rand() % 4; k > 0 && !m.data.empty(); k--)
			m.data[std::rand() % m.data.size()] = uint8_t(std::rand());
		m.data.resize(m.data.size() - std::min<size_t>(m.data.size(), std::rand() % 4));
		m.data.shrink_to_fit();		// a read behind the end is seen by the sanitizer
		texts += DecodeDmrText(m, t) != EDmrTextFormat::unknown;

		// any bytes split: nothing is lost, every part fits
		std::string text(std::rand() % 40, ' '), joined;
		for (auto &c : text)
			c = std::rand() % 4 ? char(std::rand() % 255 + 1) : ' ';
		const size_t units = 2 + std::rand() % 20;
		for (const auto &part : SplitDmrText(text, units))
		{
			CHECK(EncodeDmrText(standard, part, 1, 2, 0, m) && m.data.size() <= 28 + 2 * units);
			joined += part;
		}
		CHECK(joined == text);
	}
	CHECK(texts > 1000);
}

static std::string KindOf(const std::vector<SDmrBurst> &bursts)
{
	CDmrDataAssembler a;
	for (const auto &b : bursts)
		a.Add(b.dataType, b.data);
	return DmrKind(a);
}

// the kinds in the log
static void Kinds()
{
	const auto kind = [](const SDmrMessage &m) { return KindOf(EncodeDmrMessage(m, 1, 2)); };
	SDmrMessage m;
	CHECK(EncodeDmrText(motorola, GRUSS, 1234567, 1234568, 1, m) && kind(m) == "text");
	auto whole = EncodeDmrMessage(m, 1, 0);
	CHECK(EncodeDmrText(standard, GRUSS, 1234567, 1234568, 1, m) && kind(m) == "text");
	CHECK(KindOf(Bursts(tmsAck)) == "response");
	CHECK(KindOf(EncodeDmrResponse(m, kDmrAck, 1, 2)) == "response");
	// a radio's answer to a location request and its registration, with a compressed header
	CHECK(kind(Compressed(0x5F, Hex("0b0722047fffffff38"))) == "position");
	CHECK(kind(Compressed(0x61, Hex("000cf02007" "31323334303031" "0000"))) == "registration");
	// the ports themselves, there and in an IP packet
	CHECK(kind(Packet(3, Hex("00070000000fa10fa1" "0b0722047fffffff38"))) == "position");
	CHECK(kind(Packet(4, Hex("450000200001000040110000" "0c12d687" "0c12d688" "0fa50fa5000c0000" "0002bf01"))) == "registration");
	// what the code does not know
	CHECK(kind(Compressed(5, Hex("0041"))) == "data");
	CHECK(kind(Packet(4, Hex("0102030405"))) == "data");
	CHECK(kind(Compressed(98, Hex("0001d0"))) == "data");	// the text port without a text
	m.sap = 9;		// a second header is to say what it is
	CHECK(kind(m) == "data");
	// a block that is damaged or did not come
	auto bad = whole;
	bad[2].data[0] ^= 0xFF;
	bad[2].data[3] ^= 0xFF;
	bad[2].data[7] ^= 0xFF;
	CHECK(KindOf(bad) == "damaged");
	bad = whole;
	bad.erase(bad.begin() + 2);
	CHECK(KindOf(bad) == "damaged");
	whole.pop_back();
	CHECK(KindOf(whole) == "damaged");
}

int main()
{
	std::srand(1);
	Tms();
	Standard();
	DefinedShortData();
	Hytera();
	Headers();
	Kinds();
	WholeMessages();
	RoundTrips();
	Split();
	Group();
	Random();
	if (g_Failures)
		return 1;
	std::printf("t_dmr_text ok\n");
	return 0;
}
