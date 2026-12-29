// DmrLocation -- Motorola's registration (ARS) and location (LRRP) messages in DMR packet data
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later
//
// Neither is published. The messages urfd sends and the usual answers are as a Motorola R7
// exchanges them with a network. The other tokens and the number formats are facts taken from
// public descriptions, no code of them is used: ok-dmrlib (AGPL 3; motorola/lrrp.py, mbxml.py,
// automatic_registration_service.py), RadioFoundry (MIT; core/dmr/dmrLrrp.c, docs/spec) and, for
// the sign of the coordinates, DSD-FME (GPL 2; dmr_pdu.c)

#include "DmrLocation.h"

// first byte of a registration message behind its length: flags, then the type
enum : uint8_t { ARS_TYPE = 0x0F, ARS_ON = 0x00, ARS_OFF = 0x01 };

enum : uint8_t { LRRP_START = 0x09, LRRP_ANSWER = 0x0B, LRRP_REPORT = 0x0D, LRRP_STOP = 0x0F };

// tokens of a request, then those of an answer or report
enum : uint8_t
{
	REQ_ID = 0x22, REQ_ALTITUDE = 0x54, REQ_DIRECTION = 0x57, REQ_SPEED = 0x62, REQ_PERIODIC = 0x34, REQ_INTERVAL = 0x31,

	TOK_ID = 0x22, TOK_ID_BYTE = 0x23,
	TOK_TIME = 0x34, TOK_TIME2 = 0x35, TOK_VERSION = 0x36,
	TOK_RESULT = 0x37, TOK_RESULT_OK = 0x38,
	TOK_CIRCLE = 0x51, TOK_CIRCLE_3D = 0x54, TOK_CIRCLE_3D2 = 0x55,	// with a radius; 3D: then altitude and its accuracy
	TOK_DIRECTION = 0x56, TOK_CONFIDENCE = 0x65,
	TOK_POINT = 0x66, TOK_POINT_3D = 0x69, TOK_POINT_3D_ACC = 0x6A,
	TOK_BYTE = 0x6B, TOK_SPEED = 0x6C, TOK_SPEED_UP = 0x70
};

namespace
{
// reads on behind the end as zeros, and says so
class CReader
{
public:
	CReader(const uint8_t *p, size_t n) : m_P(p), m_Left(n) {}
	bool IsGood(void) const { return m_Good; }
	bool HasMore(void) const { return m_Good && m_Left; }

	uint8_t Byte(void)
	{
		if (!m_Left)
		{
			m_Good = false;
			return 0;
		}
		m_Left--;
		return *m_P++;
	}
	void Skip(size_t n)
	{
		while (n-- && m_Good)
			Byte();
	}
	uint32_t Get32(void)
	{
		uint32_t v = 0;
		for (int i = 0; i < 4; i++)
			v = (v << 8) | Byte();
		return v;
	}
	// 7 bits a byte, the top bit says that another one follows
	uint32_t Number(void) { return Rest(0, Byte()); }
	double Float(void)
	{
		const double whole = Number();
		return whole + Fraction();
	}
	// the first byte has the sign in its second bit
	double SignedFloat(void)
	{
		const uint8_t first = Byte();
		const double whole = (first & 0x80) ? Rest(first & 0x3F, Byte()) : first & 0x3F;
		const double value = whole + Fraction();
		return (first & 0x40) ? -value : value;
	}

private:
	uint32_t Rest(uint32_t v, uint8_t b)
	{
		for (int n = 1; ; n++)
		{
			v = (v << 7) | (b & 0x7F);
			if (!(b & 0x80))
				return v;
			if (5 == n)
				m_Good = false;
			if (!m_Good)
				return 0;
			b = Byte();
		}
	}
	double Fraction(void)
	{
		double value = 0.0, unit = 1.0;
		uint8_t b;
		do
		{
			b = Byte();
			unit /= 128;
			value += (b & 0x7F) * unit;
		}
		while (b & 0x80);
		return value;
	}

	const uint8_t *m_P;
	size_t m_Left;
	bool m_Good = true;
};
}

////////////////////////////////////////////////////////////////////////////////////////
// registration

EDmrRegistration DecodeDmrRegistration(const DmrBytes &data)
{
	if (data.size() < 3)
		return EDmrRegistration::none;
	const size_t length = (size_t(data[0]) << 8) | data[1];
	if (0 == length || length + 2 > data.size())
		return EDmrRegistration::none;
	switch (data[2] & ARS_TYPE)
	{
	case ARS_ON:  return EDmrRegistration::on;
	case ARS_OFF: return EDmrRegistration::off;
	}
	return EDmrRegistration::none;
}

DmrBytes EncodeRegistrationAck(void)
{
	return { 0x00, 0x02, 0xBF, 0x01 };
}

////////////////////////////////////////////////////////////////////////////////////////
// location

// The latitude has a sign bit and 31 bits for 90 degrees, the longitude is a two's complement
// number, 32 bits for 360 degrees
static void ReadPlace(CReader &r, SDmrPosition &p)
{
	const uint32_t lat = r.Get32(), lon = r.Get32();
	p.lat = (lat & 0x7FFFFFFF) * (90.0 / 2147483648.0) * ((lat & 0x80000000) ? -1 : 1);
	p.lon = int32_t(lon) * (360.0 / 4294967296.0);
}

// what a token has is read; false: it is not known, nor how long it is
static bool ReadToken(CReader &r, SDmrLocation &location)
{
	const uint8_t token = r.Byte();
	SDmrPosition p;
	switch (token)
	{
	case TOK_ID:
	case TOK_ID_BYTE:
	{
		const uint32_t length = (TOK_ID == token) ? r.Number() : 1;
		uint32_t id = 0;
		for (uint32_t i = 0; i < length && r.IsGood(); i++)
			id = (id << 8) | r.Byte();
		location.request = id;
		return true;
	}
	case TOK_TIME:
	case TOK_TIME2:
		r.Skip(5);
		return true;
	case TOK_VERSION:
		r.Number();
		return true;
	case TOK_CONFIDENCE:
	case TOK_BYTE:
		r.Byte();
		return true;
	case TOK_RESULT:
		location.result = r.Number();
		return true;
	case TOK_RESULT_OK:
		location.result = 0;
		return true;
	case TOK_CIRCLE:
	case TOK_CIRCLE_3D:
	case TOK_CIRCLE_3D2:
	case TOK_POINT:
	case TOK_POINT_3D:
	case TOK_POINT_3D_ACC:
		ReadPlace(r, p);
		if (TOK_CIRCLE == token || TOK_CIRCLE_3D == token || TOK_CIRCLE_3D2 == token)
			r.Float();
		if (TOK_CIRCLE != token && TOK_POINT != token)
			p.altitude = r.SignedFloat();
		if (TOK_CIRCLE_3D == token || TOK_CIRCLE_3D2 == token || TOK_POINT_3D_ACC == token)
			r.Float();
		if (r.IsGood())
			location.position = p;
		return true;
	case TOK_SPEED:
	{
		const double speed = r.Float();
		if (r.IsGood() && location.position)
			location.position->speed = speed;
		return true;
	}
	case TOK_SPEED_UP:
		r.SignedFloat();
		return true;
	case TOK_DIRECTION:
	{
		const unsigned course = 2 * r.Byte();
		if (r.IsGood() && location.position && course < 360)
			location.position->course = course;
		return true;
	}
	}
	return false;
}

bool DecodeDmrLocation(const DmrBytes &data, SDmrLocation &location)
{
	location = SDmrLocation();
	if (data.size() < 2)
		return false;
	if (LRRP_ANSWER == data[0])
		location.type = SDmrLocation::EType::answer;
	else if (LRRP_REPORT != data[0])
		return false;
	CReader head(data.data() + 1, data.size() - 1);
	const uint32_t length = head.Number();
	const size_t begin = length < 0x80 ? 2 : 3;
	if (!head.IsGood() || begin + length > data.size())
		return false;

	CReader r(data.data() + begin, length);
	while (r.HasMore() && ReadToken(r, location))
		;
	// a message that ends within a token is damaged; behind one that is not known nothing can be read
	return r.IsGood();
}

static DmrBytes Request(uint8_t type, const DmrBytes &tokens)
{
	DmrBytes v = { type, uint8_t(6 + tokens.size()), REQ_ID, 4 };
	for (int shift = 24; shift >= 0; shift -= 8)
		v.push_back(uint8_t(kDmrLocationRequest >> shift));
	v.insert(v.end(), tokens.begin(), tokens.end());
	return v;
}

DmrBytes EncodeLocationStart(unsigned seconds)
{
	DmrBytes tokens = { REQ_ALTITUDE, REQ_SPEED, REQ_DIRECTION, REQ_PERIODIC, REQ_INTERVAL };
	if (seconds > 0x7F)
		tokens.push_back(uint8_t(0x80 | ((seconds >> 7) & 0x7F)));	// up to 16383
	tokens.push_back(uint8_t(seconds & 0x7F));
	return Request(LRRP_START, tokens);
}

DmrBytes EncodeLocationStop(void)
{
	return Request(LRRP_STOP, {});
}
