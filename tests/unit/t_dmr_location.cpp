// t_dmr_location -- registration and location messages of DMR radios (DmrLocation.h), and their way
// through an exchange (DmrExchange.h). All positions are made up

#include <cmath>
#include <cstdio>
#include <string>
#include "AprsPacket.h"
#include "DmrExchange.h"
#include "DmrLocation.h"
#include "check.h"
#include "dmr_bursts.h"

static constexpr uint32_t RADIO = 1234567, NUMBER = 262999;

static bool Near(double a, double b) { return std::fabs(a - b) < 1e-6; }

static SDmrLocation Read(const std::string &hex)
{
	SDmrLocation l;
	CHECK(DecodeDmrLocation(Hex(hex), l));
	return l;
}

static bool Damaged(const std::string &hex)
{
	SDmrLocation l;
	return !DecodeDmrLocation(Hex(hex), l);
}

static void Registration()
{
	const auto on = Hex("000cf020" "07" "31323334353637" "0000");
	CHECK(EDmrRegistration::on == DecodeDmrRegistration(on));
	CHECK(EDmrRegistration::off == DecodeDmrRegistration(Hex("0001" "31")));
	CHECK(EDmrRegistration::none == DecodeDmrRegistration(Hex("0001" "74")));	// a status query
	CHECK(EDmrRegistration::none == DecodeDmrRegistration(DmrBytes(on.begin(), on.end() - 1)));
	CHECK(EDmrRegistration::none == DecodeDmrRegistration({}));
	CHECK(EDmrRegistration::none == DecodeDmrRegistration(Hex("0000f0")));
	CHECK(EncodeRegistrationAck() == Hex("0002bf01"));
}

static void Requests()
{
	CHECK(EncodeLocationStart(120) == Hex("090c22047fffffff546257343178"));
	CHECK(EncodeLocationStart(60) == Hex("090c22047fffffff54625734313c"));
	CHECK(EncodeLocationStart(300) == Hex("090d22047fffffff5462573431822c"));
	CHECK(EncodeLocationStart(3600) == Hex("090d22047fffffff54625734319c10"));
	CHECK(EncodeLocationStop() == Hex("0f0622047fffffff"));
}

static void Answers()
{
	auto l = Read("0b0722047fffffff38");
	CHECK(SDmrLocation::EType::answer == l.type && kDmrLocationRequest == l.request && !l.result && !l.position);
	l = Read("0b0822047fffffff3716");
	CHECK(SDmrLocation::EType::answer == l.type && 0x16 == l.result);
	CHECK(!IsDmrNoPosition(l.result) && IsDmrNoPosition(0x10));
	l = Read("0b0922047fffffff378400");
	CHECK(0x200 == l.result && IsDmrNoPosition(l.result));
	l = Read("0d0822047fffffff3710");
	CHECK(SDmrLocation::EType::report == l.type && kDmrLocationRequest == l.request && 0x10 == l.result && !l.position);
}

static void Positions()
{
	// as an R7 sends it: 45 N, 90 E, 314.7 m, 11 m/s, 270 degrees, a vertical speed
	const std::string r7 = "0d1a22047fffffff" "69" "40000000" "40000000" "823a5d" "6c0b02" "5687" "704003";
	auto l = Read(r7);
	CHECK(kDmrLocationRequest == l.request && l.position);
	if (!l.position)
		return;
	CHECK(Near(45, l.position->lat) && Near(90, l.position->lon));
	CHECK(Near(314 + 93.0 / 128, l.position->altitude.value_or(0)));
	CHECK(Near(11 + 2.0 / 128, l.position->speed.value_or(0)));
	CHECK(270 == l.position->course.value_or(0));
	CHECK("270/021/A=001032" == AprsMotion(l.position->speed, l.position->course, l.position->altitude));
	CHECK("000/021/A=001032" == AprsMotion(l.position->speed, {}, l.position->altitude));

	// the other kind: request id 1, a circle, in both ways to write the id
	for (const char *hex : { "0d0e220101" "51" "20000000" "10000000" "0a00", "0d0d2301" "51" "20000000" "10000000" "0a00" })
	{
		l = Read(hex);
		CHECK(1 == l.request && l.position && Near(22.5, l.position->lat) && Near(22.5, l.position->lon) && !l.position->altitude && !l.position->speed);
	}

	// the four quarters: the latitude has a sign bit, the longitude is a two's complement number
	const struct { const char *place; double lat, lon; } quarters[] = {
		{ "2000000020000000", 22.5, 45 }, { "20000000e0000000", 22.5, -45 },
		{ "a000000020000000", -22.5, 45 }, { "a0000000e0000000", -22.5, -45 } };
	for (const auto &q : quarters)
	{
		l = Read(std::string("0d0f22047fffffff66") + q.place);
		CHECK(l.position && Near(q.lat, l.position->lat) && Near(q.lon, l.position->lon));
	}

	// a time before the place, other tokens behind it; below sea level; one that is not known
	l = Read("0d1b22047fffffff" "341f4d123456" "6a" "20000000" "10000000" "4c40" "0500" "6532");
	CHECK(l.position && l.position->altitude && Near(-12.5, *l.position->altitude));
	CHECK("/A=-00041" == AprsMotion({}, 90, l.position->altitude));
	l = Read("0d1422047fffffff" "66" "20000000" "10000000" "6c0b02" "ff01");
	CHECK(l.position && l.position->speed);
	l = Read("0d1222047fffffff" "7e00" "66" "20000000" "1000000000");
	CHECK(!l.position);

	// cut anywhere, or not one of these
	const auto whole = Hex(r7);
	for (size_t n = 0; n < whole.size(); n++)
	{
		SDmrLocation cut;
		CHECK(!DecodeDmrLocation(DmrBytes(whole.begin(), whole.begin() + n), cut) && !cut.position);
	}
	CHECK(Damaged("0d0922047fffffff662000"));	// its length is right, the place is not whole
	CHECK(Damaged("0d0222ff"));
	CHECK(Damaged("090c22047fffffff546257343178"));
}

static void Packets()
{
	CHECK("" == AprsMotion({}, {}, {}));
	CHECK("360/000" == AprsMotion(0.0, 0, {}));
	CHECK("090/999" == AprsMotion(5000.0, 90, {}));
	CHECK(Near(22.5, AprsSent(22.5, 0)) && Near(-22.5, AprsSent(-22.500001, 0)));
	CHECK(Near(22 + 35.0 / 60, AprsSent(22.51, 3)));	// 22 30.60: the ten minutes from 30 to 40
	CHECK(Near(-22.5, AprsSent(-22.1, 4)));
}

// a compressed header as a radio has it, the network's whole one, and the exchange that sends it
static void Datagrams()
{
	SDmrMessage msg;
	msg.dpf = 3;
	msg.sap = 3;
	msg.data = Hex("1234016161" "0002bf01");
	SDmrDatagram d;
	CHECK(DecodeDmrDatagram(msg, d) && kDmrRegistrationPort == d.from && kDmrRegistrationPort == d.to && Hex("0002bf01") == d.data);
	msg.data = Hex("1234015f5f" "0b0722047fffffff38");
	CHECK(DecodeDmrDatagram(msg, d) && kDmrPositionPort == d.to && 9 == d.data.size());
	msg.dpf = 1;
	CHECK(!DecodeDmrDatagram(msg, d));

	using ms = std::chrono::milliseconds;
	const auto start = DmrClock::time_point(std::chrono::hours(1000));
	for (const bool answers : { true, false })
	{
		CDmrExchange x { RADIO, NUMBER, 7 };
		CDmrDataAssembler data;
		std::vector<int> sent;
		std::optional<EDmrEnd> end;
		x.SendData(kDmrPositionPort, EncodeLocationStop(), start);
		CHECK(x.IsBusy() && x.IsUnderWay());
		int now = 0;
		for (; now < 30000 && !end; now += 10)
		{
			SDmrBurst b;
			bool first = false;
			if (x.NextBurst(start + ms(now), b, first) && data.Add(b.dataType, b.data))
			{
				sent.push_back(now);
				const auto &p = data.Get();
				CHECK(EDmrDataError::none == data.Error() && p.confirmed && RADIO == p.dst && NUMBER == p.src);
				CHECK(DecodeDmrDatagram(p, d) && kDmrPositionPort == d.from && kDmrPositionPort == d.to && EncodeLocationStop() == d.data);
				CHECK(13 == p.data.at(12) && 12 == p.data.at(16));	// from the network's address to the radio's
				if (answers && 2 == sent.size())
				{
					CDmrDataAssembler a;
					for (const auto &r : EncodeDmrResponse(p, kDmrAck, 1, 0))
						a.Add(r.dataType, r.data);
					CHECK(EDmrGot::nothing == x.Received(a, start + ms(now)));
				}
			}
			end = x.TextEnd(start + ms(now));
		}
		CHECK(end == (answers ? EDmrEnd::confirmed : EDmrEnd::unconfirmed));
		CHECK(sent.size() == (answers ? 2u : 3u) && sent[1] - sent[0] > 5000 && sent[1] - sent[0] < 7000);
		CHECK(!x.HasText());
	}

	// what the radio sent is taken without a text
	CDmrExchange x { RADIO, NUMBER, 7 };
	SDmrMessage report;
	EncodeDmrDatagram(RADIO, NUMBER, kDmrPositionPort, 3, Hex("0b0722047fffffff38"), report);
	CDmrDataAssembler a;
	for (const auto &b : EncodeDmrMessage(report, 1, 0))
		a.Add(b.dataType, b.data);
	CHECK(EDmrGot::unknown == x.Received(a, start) && !x.IsBusy());
	x.Acknowledge();
	SDmrBurst b;
	bool first = false;
	CDmrDataAssembler answer;
	for (int now = 0; now < 1000; now += 10)
		if (x.NextBurst(start + ms(now), b, first))
			answer.Add(b.dataType, b.data);
	CHECK(answer.Get().Acknowledges(3) && !x.IsBusy());
}

int main()
{
	Registration();
	Requests();
	Answers();
	Positions();
	Packets();
	Datagrams();
	std::printf("t_dmr_location %s\n", g_Failures ? "FAILED" : "ok");
	return g_Failures ? 1 : 0;
}
