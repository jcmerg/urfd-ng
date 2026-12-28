// DmrText -- the text messages in DMR packet data
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later
//
// Sources: ETSI TS 102 361-3 (V1.3.1) for the IP bearer, its addresses (5.1.1), compressed
// headers (7.2) and text on UDP port 5016 (5.7.1); TS 102 361-1 (V2.7.1), table 9.50, for the
// formats of defined short data; for Motorola's TMS, which is not published, RadioFoundry
// (docs/spec/dmr-data.md, 5.1) and ok-dmrlib (text_messaging_service.py), both from captures

#include <algorithm>
#include <set>
#include <vector>

#include "DmrText.h"

enum : uint8_t { DPF_UNCONFIRMED = 2, DPF_CONFIRMED = 3, DPF_DEFINED_SHORT = 13 };
enum : uint8_t { SAP_COMPRESSED = 3, SAP_IP = 4, SAP_SHORT_DATA = 10 };
enum : uint16_t { PORT_POSITION = 4001, PORT_REGISTRATION = kDmrRegistrationPort, PORT_TMS = 4007, PORT_TEXT = 5016 };

// the first byte of a TMS message behind its length
enum : uint8_t { TMS_NUMBERED = 0x80, TMS_WANTS_ACK = 0x40, TMS_ALWAYS = 0x20, TMS_TYPE = 0x1F, TMS_TEXT = 0, TMS_ACK = 0x1F };
static constexpr uint8_t TMS_UTF16LE = 4;

static constexpr uint32_t kReplacement = 0xFFFD;

struct SSpan { const uint8_t *p; size_t n; };

static uint16_t Get16(const uint8_t *p) { return (uint16_t(p[0]) << 8) | p[1]; }

static void Put16(std::vector<uint8_t> &v, uint16_t value)
{
	v.push_back(uint8_t(value >> 8));
	v.push_back(uint8_t(value));
}

////////////////////////////////////////////////////////////////////////////////////////
// Characters

static void Append(std::string &utf8, uint32_t c)
{
	if (c < 0x80)
		utf8 += char(c);
	else if (c < 0x800)
	{
		utf8 += char(0xC0 | (c >> 6));
		utf8 += char(0x80 | (c & 0x3F));
	}
	else if (c < 0x10000)
	{
		utf8 += char(0xE0 | (c >> 12));
		utf8 += char(0x80 | ((c >> 6) & 0x3F));
		utf8 += char(0x80 | (c & 0x3F));
	}
	else
	{
		utf8 += char(0xF0 | (c >> 18));
		utf8 += char(0x80 | ((c >> 12) & 0x3F));
		utf8 += char(0x80 | ((c >> 6) & 0x3F));
		utf8 += char(0x80 | (c & 0x3F));
	}
}

// the next character of a UTF-8 text, what is none replaced
static uint32_t Next(SSpan &s)
{
	const uint8_t first = *s.p++;
	s.n--;
	if (first < 0x80)
		return first;
	const unsigned more = first >= 0xF0 ? 3 : first >= 0xE0 ? 2 : 1;
	if (first < 0xC0 || first > 0xF7)
		return kReplacement;
	uint32_t c = first & (0x3F >> more);
	for (unsigned i = 0; i < more; i++)
	{
		if (0 == s.n || (*s.p & 0xC0) != 0x80)
			return kReplacement;
		c = (c << 6) | (*s.p++ & 0x3F);
		s.n--;
	}
	static const uint32_t least[] = { 0, 0x80, 0x800, 0x10000 };
	return c < least[more] || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000) ? kReplacement : c;
}

// UTF-16 up to a zero; a byte order mark says better than bigEndian
static std::string FromUtf16(SSpan s, bool bigEndian)
{
	const auto unit = [&s, &bigEndian](size_t i) -> uint32_t { return bigEndian ? Get16(s.p + i) : (s.p[i + 1] << 8) | s.p[i]; };
	size_t i = 0;
	if (s.n >= 2 && (Get16(s.p) == 0xFEFF || Get16(s.p) == 0xFFFE))
	{
		bigEndian = Get16(s.p) == 0xFEFF;
		i = 2;
	}
	std::string utf8;
	for (; i + 1 < s.n; i += 2)
	{
		uint32_t c = unit(i);
		if (0 == c)
			break;
		if (c >= 0xD800 && c < 0xE000)
		{
			const uint32_t low = c < 0xDC00 && i + 3 < s.n ? unit(i + 2) : 0;
			if (low >= 0xDC00 && low < 0xE000)
			{
				c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
				i += 2;
			}
			else
				c = kReplacement;
		}
		Append(utf8, c);
	}
	return utf8;
}

static std::vector<uint16_t> ToUtf16(const std::string &utf8)
{
	std::vector<uint16_t> units;
	SSpan s { reinterpret_cast<const uint8_t *>(utf8.data()), utf8.size() };
	while (s.n)
	{
		const uint32_t c = Next(s);
		if (c >= 0x10000)
		{
			units.push_back(uint16_t(0xD800 + ((c - 0x10000) >> 10)));
			units.push_back(uint16_t(0xDC00 + ((c - 0x10000) & 0x3FF)));
		}
		else if (c)		// a zero would end the text at the receiver
			units.push_back(uint16_t(c));
	}
	return units;
}

////////////////////////////////////////////////////////////////////////////////////////
// To read

// the user data of a UDP datagram and the port it goes to (0 for one with an unknown index)
static bool FindUdp(const SDmrMessage &msg, SSpan &user, uint16_t &port)
{
	const uint8_t *p = msg.data.data();
	const size_t n = msg.data.size();
	if (SAP_IP == msg.sap)
	{
		if (n < 20 || (p[0] >> 4) != 4 || 17 != p[9] || (Get16(p + 6) & 0x3FFF))	// no fragments
			return false;
		const size_t head = 4 * (p[0] & 0x0F), total = Get16(p + 2);
		if (head < 20 || total > n || total < head + 8)
			return false;
		const size_t length = Get16(p + head + 4);
		if (length < 8 || length > total - head)
			return false;
		port = Get16(p + head + 2);
		user = { p + head + 8, length - 8 };
		return true;
	}
	if (SAP_COMPRESSED == msg.sap)
	{
		// IP identification, address indexes, then the indexes of both ports. A port without
		// one, index 0, follows. The top bits have the header's format, only 0 is defined
		if (n < 5 || ((p[3] | p[4]) & 0x80))
			return false;
		const size_t head = 5 + (p[3] ? 0 : 2) + (p[4] ? 0 : 2);
		if (n < head)
			return false;
		switch (p[4])
		{
		case 0:  port = Get16(p + head - 2); break;
		case 1:  port = PORT_TEXT; break;
		// Motorola's, in the range left to manufacturers; 95 and 97 as an R7 sends them
		case 95: port = PORT_POSITION; break;
		case 97: port = PORT_REGISTRATION; break;
		case 98: port = PORT_TMS; break;
		default: port = 0;
		}
		user = { p + head, n - head };
		return true;
	}
	return false;
}

// Motorola's text message service: length, header, address (its length first), then the
// number's low 5 bits, its bits 5 and 6 together with the encoding, the text. A set top bit in
// the bytes behind the address says that another one follows
static bool DecodeTms(SSpan s, SDmrText &text)
{
	if (s.n < 4)
		return false;
	const size_t end = Get16(s.p) + 2;
	const uint8_t header = s.p[2];
	size_t i = 4 + s.p[3];
	if (end > s.n || i > end)
		return false;

	uint8_t number = 0, encoding = TMS_UTF16LE;
	if (header & TMS_NUMBERED)
	{
		if (i >= end)
			return false;
		number = s.p[i] & 0x1F;
		if (s.p[i++] & 0x80)
		{
			if (i >= end)
				return false;
			number |= s.p[i] & 0x60;
			encoding = s.p[i] & 0x1F;
			while (s.p[i++] & 0x80)
				if (i >= end)
					return false;
		}
	}
	if (TMS_ACK == (header & TMS_TYPE) && (header & TMS_NUMBERED))
		text.isAck = true;
	else if (TMS_TEXT == (header & TMS_TYPE) && TMS_UTF16LE == encoding)
	{
		text.wantsAck = header & TMS_WANTS_ACK;
		text.utf8 = FromUtf16({ s.p + i, end - i }, false);
	}
	else
		return false;
	text.number = number;
	return true;
}

// ETSI has UTF-16BE. Anytone radios, set to the DMR standard, send CR LF like that and then the
// text as UTF-16LE. So behind a CR LF the order is told by the high bytes: a text's characters
// have far fewer different ones than low bytes. In a short one in Chinese, say, the difference
// is small in either order: then it is Anytone's, the only ones known to send this CR LF
static std::string DecodeIpText(SSpan s)
{
	bool bigEndian = true;
	if (s.n >= 4 && Get16(s.p) == '\r' && Get16(s.p + 2) == '\n')
	{
		s = { s.p + 4, s.n - 4 };
		std::set<uint8_t> values[2];
		for (size_t i = 0; i < s.n; i++)	// surrogates, D8 to DF, count as one
			values[i % 2].insert(0xD8 == (s.p[i] & 0xF8) ? 0xD8 : s.p[i]);
		bigEndian = 2 * values[0].size() <= values[1].size();
	}
	return FromUtf16(s, bigEndian);
}

static bool DecodeShortData(const SDmrMessage &msg, std::string &utf8)
{
	SSpan s { msg.data.data(), msg.data.size() };
	const uint8_t format = msg.shortFormat;
	if (0x02 == format)
	{
		// ISO 646, 7 bits each without a gap
		const size_t bits = 8 * s.n - std::min<size_t>(8 * s.n, msg.padBits);
		for (size_t i = 0; i + 7 <= bits; i += 7)
		{
			uint8_t c = 0;
			for (size_t k = i; k < i + 7; k++)
				c = (c << 1) | ((s.p[k / 8] >> (7 - k % 8)) & 1);
			if (0 == c)
				break;
			utf8 += char(c);
		}
	}
	else if (format >= 0x03 && format <= 0x11)
	{
		// ISO 8859: part 1 is Unicode, the others share ASCII with it
		for (size_t i = 0; i < s.n && s.p[i]; i++)
			Append(utf8, s.p[i] < 0x80 || 0x03 == format ? s.p[i] : kReplacement);
	}
	else if (0x12 == format)
	{
		while (s.n && *s.p)
			Append(utf8, Next(s));
	}
	else if (format >= 0x13 && format <= 0x15)
		utf8 = FromUtf16(s, 0x15 != format);
	else
		return false;	// binary, BCD
	return true;
}

EDmrTextFormat DecodeDmrText(const SDmrMessage &msg, SDmrText &text)
{
	text = SDmrText();
	auto format = EDmrTextFormat::unknown;
	SSpan user;
	if (DPF_DEFINED_SHORT == msg.dpf)
	{
		if (SAP_SHORT_DATA == msg.sap && DecodeShortData(msg, text.utf8))
			format = EDmrTextFormat::standard;
	}
	else if ((DPF_CONFIRMED == msg.dpf || DPF_UNCONFIRMED == msg.dpf) && FindUdp(msg, user, text.port))
	{
		if (PORT_TMS == text.port && DecodeTms(user, text))
			format = EDmrTextFormat::motorola;
		else if (PORT_TEXT == text.port)
		{
			text.utf8 = DecodeIpText(user);
			format = EDmrTextFormat::standard;
		}
	}
	// Motorola radios put CR LF in front of the text
	text.utf8.erase(0, std::min(text.utf8.size(), text.utf8.find_first_not_of("\r\n")));
	return format;
}

const char *DmrFormatName(EDmrTextFormat format)
{
	switch (format)
	{
	case EDmrTextFormat::standard: return "standard";
	case EDmrTextFormat::motorola: return "motorola";
	case EDmrTextFormat::unknown:  break;
	}
	return "unknown";
}

const char *DmrKind(const CDmrDataAssembler &packet)
{
	if (EDmrDataError::crc == packet.Error() || EDmrDataError::incomplete == packet.Error())
		return "damaged";
	if (EDmrDataError::none != packet.Error())
		return "data";
	SDmrText text;
	const auto format = DecodeDmrText(packet.Get(), text);
	if (packet.Get().IsResponse() || text.isAck)
		return "response";
	if (EDmrTextFormat::unknown != format)
		return "text";
	return PORT_POSITION == text.port ? "position" : PORT_REGISTRATION == text.port ? "registration" : "data";
}

////////////////////////////////////////////////////////////////////////////////////////
// To send

// one's complement sum (RFC 1071)
static uint16_t Checksum(const std::vector<uint8_t> &v)
{
	uint32_t sum = 0;
	for (size_t i = 0; i < v.size(); i++)
		sum += i % 2 ? v[i] : uint32_t(v[i]) << 8;
	while (sum >> 16)
		sum = (sum & 0xFFFF) + (sum >> 16);
	return uint16_t(~sum);
}

static void PutAddress(std::vector<uint8_t> &v, uint32_t id)
{
	v.push_back(12);		// a radio's network
	v.push_back(uint8_t(id >> 16));
	Put16(v, uint16_t(id));
}

// a confirmed packet with a UDP datagram from and to port
static void MakePacket(uint32_t src, uint32_t dst, uint16_t port, uint16_t number, const std::vector<uint8_t> &user, SDmrMessage &msg)
{
	const uint16_t length = uint16_t(8 + user.size());
	std::vector<uint8_t> udp;
	Put16(udp, port);
	Put16(udp, port);
	Put16(udp, length);
	Put16(udp, 0);
	udp.insert(udp.end(), user.begin(), user.end());
	// its checksum is over addresses, protocol and length as well (RFC 768)
	std::vector<uint8_t> sum;
	PutAddress(sum, src);
	PutAddress(sum, dst);
	Put16(sum, 17);
	Put16(sum, length);
	sum.insert(sum.end(), udp.begin(), udp.end());
	const uint16_t check = Checksum(sum) ? Checksum(sum) : 0xFFFF;
	udp[6] = uint8_t(check >> 8);
	udp[7] = uint8_t(check);

	std::vector<uint8_t> ip = { 0x45, 0 };
	Put16(ip, 20 + length);
	Put16(ip, number);
	Put16(ip, 0);
	ip.push_back(64);		// time to live
	ip.push_back(17);		// UDP
	Put16(ip, 0);
	PutAddress(ip, src);
	PutAddress(ip, dst);
	const uint16_t head = Checksum(ip);
	ip[10] = uint8_t(head >> 8);
	ip[11] = uint8_t(head);
	ip.insert(ip.end(), udp.begin(), udp.end());

	msg = SDmrMessage();
	msg.src = src;
	msg.dst = dst;
	msg.sap = SAP_IP;
	msg.dpf = DPF_CONFIRMED;
	msg.confirmed = msg.wantsAck = true;
	msg.ns = number & 7;
	msg.data = ip;
}

bool EncodeDmrText(EDmrTextFormat format, const std::string &utf8, uint32_t src, uint32_t dst, uint16_t number, SDmrMessage &msg)
{
	const auto units = ToUtf16(utf8);
	if (EDmrTextFormat::unknown == format || units.empty() || units.size() > kDmrTextUnits)
		return false;

	std::vector<uint8_t> user;
	if (EDmrTextFormat::standard == format)
	{
		for (const auto u : units)
			Put16(user, u);
		MakePacket(src, dst, PORT_TEXT, number, user, msg);
		return true;
	}
	Put16(user, uint16_t(4 + 2 * units.size()));
	user.push_back(TMS_NUMBERED | TMS_WANTS_ACK | TMS_ALWAYS | TMS_TEXT);
	user.push_back(0);		// no address
	user.push_back(0x80 | (number & 0x1F));
	user.push_back((number & 0x60) | TMS_UTF16LE);
	for (const auto u : units)
	{
		user.push_back(uint8_t(u));
		user.push_back(uint8_t(u >> 8));
	}
	MakePacket(src, dst, PORT_TMS, number, user, msg);
	return true;
}

std::vector<std::string> SplitDmrText(const std::string &utf8, size_t units)
{
	std::vector<std::string> parts;
	SSpan s { reinterpret_cast<const uint8_t *>(utf8.data()), utf8.size() };
	const uint8_t *begin = s.p, *space = nullptr;	// of this part, and behind its last good space
	size_t used = 0, usedAtSpace = 0;
	while (s.n)
	{
		const uint8_t *here = s.p;
		const uint32_t c = Next(s);
		const size_t size = c >= 0x10000 ? 2 : c ? 1 : 0;
		if (used + size > units && here > begin)
		{
			const uint8_t *cut = space ? space : here;
			parts.emplace_back(begin, cut);
			used = space ? used - usedAtSpace : 0;
			begin = cut;
			space = nullptr;
		}
		used += size;
		if (' ' == c && 2 * used > units)
		{
			space = s.p;
			usedAtSpace = used;
		}
	}
	if (s.p > begin)
		parts.emplace_back(begin, s.p);
	return parts;
}

void EncodeTmsAck(const SDmrMessage &received, const SDmrText &text, uint16_t number, SDmrMessage &msg)
{
	std::vector<uint8_t> user = { 0, 3, TMS_NUMBERED | TMS_ALWAYS | TMS_ACK, 0, uint8_t(text.number & 0x1F) };
	if (text.number > 0x1F)
	{
		user[1] = 4;
		user[4] |= 0x80;
		user.push_back(text.number & 0x60);
	}
	MakePacket(received.dst, received.src, PORT_TMS, number, user, msg);
}
