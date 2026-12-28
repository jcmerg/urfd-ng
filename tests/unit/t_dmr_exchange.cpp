// t_dmr_exchange -- text messages between a radio and a station of another protocol (DmrExchange.h)

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>
#include "DmrExchange.h"
#include "check.h"
#include "dmr_bursts.h"

using ms = std::chrono::milliseconds;

static constexpr uint32_t RADIO = 1234567, STATION = 1234568;
static const std::string TEXT = "Gr\xC3\xBC\xC3\x9F" "e \xF0\x9F\x98\x80";	// umlauts and an emoji
static constexpr auto motorola = EDmrTextFormat::motorola, hytera = EDmrTextFormat::hytera, standard = EDmrTextFormat::standard;

// a packet that went out: when its first and last burst did, and what is in it
struct SOut
{
	int begin, end;		// ms
	unsigned preambles;
	SDmrMessage msg;
	EDmrTextFormat format;
	SDmrText text;
};

// the exchange on a slot, 10 ms at a time
struct SAir
{
	CDmrExchange x { RADIO, STATION, 1022 };
	int now = 0;	// ms
	int last = -1000;	// the last burst
	std::vector<SOut> out;
	std::vector<std::pair<int, EDmrEnd>> ends;
	CDmrDataAssembler data;
	bool talks = false;		// the radio: nothing goes out

	DmrClock::time_point Time() const { return DmrClock::time_point(std::chrono::hours(1000)) + ms(now); }

	void Run(int time)
	{
		for (const int until = now + time; now < until; now += 10)
		{
			SDmrBurst b;
			bool first = false;
			if (!talks && x.NextBurst(Time(), b, first))
			{
				CHECK(now - last >= 60);
				last = now;
				if (first)
					out.push_back({ now, now, 0, {}, EDmrTextFormat::unknown, {} });
				CHECK(!out.empty());
				auto &o = out.back();
				o.end = now;
				if (CSBK == b.dataType)
					o.preambles++;
				if (data.Add(b.dataType, b.data) || HEADER == b.dataType)
				{
					o.msg = data.Get();
					if (EDmrDataError::none == data.Error())
						o.format = DecodeDmrText(o.msg, o.text);
				}
			}
			if (const auto end = x.TextEnd(Time()))
				ends.emplace_back(now, *end);
		}
	}
	EDmrGot Radio(const std::vector<SDmrBurst> &bursts, size_t lost = ~size_t(0))
	{
		CDmrDataAssembler a;
		for (size_t i = 0; i < bursts.size(); i++)
			if (i != lost)
				a.Add(bursts[i].dataType, bursts[i].data);
		return x.Received(a, Time());
	}
	EDmrGot Respond(const SOut &o, uint8_t code) { return Radio(EncodeDmrResponse(o.msg, code, 1, 0)); }
	EDmrGot AckText(const SOut &o)
	{
		SDmrMessage msg;
		EncodeTextAck(o.format, o.msg, o.text, 5, msg);
		return Radio(EncodeDmrMessage(msg, 1, 0));
	}
	// one that did not go out is empty
	SOut Out(size_t i) const { return i < out.size() ? out[i] : SOut{}; }
	size_t Texts() const { return std::count_if(out.begin(), out.end(), [](const SOut &o) { return !o.text.utf8.empty(); }); }
};

static std::pair<int, EDmrEnd> End(const SAir &a) { return a.ends.empty() ? std::make_pair(-1, EDmrEnd::refused) : a.ends[0]; }

static SDmrMessage Written(EDmrTextFormat format, const std::string &text, uint16_t number)
{
	SDmrMessage msg;
	CHECK(EncodeDmrText(format, text, RADIO, STATION, number, msg));
	return msg;
}

static bool IsResponse(const SOut &o, uint8_t code, const SDmrMessage &to)
{
	return o.msg.IsResponse() && o.msg.response == (code | to.ns) && o.msg.src == STATION && o.msg.dst == RADIO && o.msg.sap == to.sap && 1 == o.preambles;
}

// confirmed by the response; the slot stays the exchange's until the TMS acknowledgement is through
static void Sent()
{
	SAir a;
	CHECK(!a.x.IsBusy() && a.x.IsOver(a.Time()));
	CHECK(a.x.Send(motorola, TEXT, a.Time()));
	a.Run(2000);
	CHECK(a.out.size() == 1 && a.ends.empty());
	const auto o = a.Out(0);
	CHECK(o.preambles == 1 && o.format == motorola && o.text.utf8 == TEXT && o.text.wantsAck);
	CHECK(o.msg.confirmed && o.msg.src == STATION && o.msg.dst == RADIO && o.msg.rate == RATE_34);
	CHECK(EDmrGot::nothing == a.Respond(o, kDmrAck));
	a.Run(1000);
	CHECK(a.ends.size() == 1 && End(a).second == EDmrEnd::confirmed);
	CHECK(a.x.IsBusy() && a.x.HasText());
	CHECK(EDmrGot::nothing == a.AckText(o));
	CHECK(!a.x.HasText());
	a.Run(20000);
	CHECK(a.out.size() == 2 && a.ends.size() == 1);
	CHECK(IsResponse(a.Out(1), kDmrAck, Written(motorola, "x", 5)));
	CHECK(!a.x.IsBusy() && a.x.IsOver(a.Time()));
}

// Hytera's: its acknowledgement is waited for as Motorola's, and given to the ports of its text
static void Hytera()
{
	SAir a;
	CHECK(a.x.Send({ hytera, 4100, 5016 }, TEXT, a.Time()));
	a.Run(2000);
	const auto o = a.Out(0);
	CHECK(o.format == hytera && o.text.utf8 == TEXT && o.text.number == 1022 && o.text.radioPort == 5016 && o.text.port == 4100);
	CHECK(EDmrGot::nothing == a.Respond(o, kDmrAck));
	CHECK(a.x.HasText());
	// one of another text does not count
	auto other = o;
	other.text.number = 1021;
	a.AckText(other);
	CHECK(a.x.HasText());
	a.AckText(o);
	CHECK(!a.x.HasText());
	a.Run(1000);
	CHECK(a.ends.size() == 1 && End(a).second == EDmrEnd::confirmed);

	SAir b;
	SDmrMessage msg;
	CHECK(EncodeDmrText({ hytera, 5016, 4100 }, TEXT, RADIO, STATION, 300, msg));
	CHECK(EDmrGot::text == b.Radio(EncodeDmrMessage(msg, 1, 0)) && b.x.TextFormat() == hytera);
	b.x.Accept(b.Time());
	b.Run(6000);
	const auto ack = b.Out(1);
	CHECK(b.out.size() == 2 && IsResponse(b.Out(0), kDmrAck, msg));
	CHECK(ack.format == hytera && ack.text.isAck && ack.text.number == 300 && ack.text.radioPort == 5016 && ack.text.port == 4100);
}

static void StandardIsOverWithTheResponse()
{
	SAir a;
	CHECK(a.x.Send(standard, TEXT, a.Time()));
	a.Run(2000);
	CHECK(a.out.size() == 1 && a.Out(0).format == standard && a.Out(0).text.utf8 == TEXT);
	a.Respond(a.Out(0), kDmrAck);
	CHECK(!a.x.IsBusy());
	a.Run(20000);
	CHECK(a.out.size() == 1 && a.ends.size() == 1 && End(a).second == EDmrEnd::confirmed);
}

// three packets, each with the next N(S) and the same text number, then the end
static void NotConfirmed()
{
	SAir a;
	a.x.Send(motorola, TEXT, a.Time());
	a.Run(40000);
	CHECK(a.out.size() == 3);
	for (size_t i = 0; i < a.out.size(); i++)
	{
		CHECK(a.Out(i).preambles == 1 && a.Out(i).text.utf8 == TEXT && a.Out(i).text.number == a.Out(0).text.number);
		CHECK(a.Out(i).msg.ns == ((a.Out(0).msg.ns + i) & 7));
		if (i)
			CHECK(a.Out(i).begin - a.Out(i - 1).end >= 5000 && a.Out(i).begin - a.Out(i - 1).end < 6000);
	}
	CHECK(a.ends.size() == 1 && End(a).second == EDmrEnd::unconfirmed && End(a).first >= a.Out(2).end + 5000);
	CHECK(!a.x.IsBusy());
}

// a response to an earlier try counts, one to another packet does not
static void LateResponse()
{
	SAir a;
	a.x.Send(standard, TEXT, a.Time());
	a.Run(8000);
	CHECK(a.out.size() == 2);
	auto other = a.Out(1);
	other.msg.ns = (other.msg.ns + 1) & 7;
	a.Respond(other, kDmrAck);
	CHECK(a.x.HasText());
	a.Respond(a.Out(0), kDmrAck);
	CHECK(!a.x.HasText());
	a.Run(20000);
	CHECK(a.out.size() == 2 && a.ends.size() == 1 && End(a).second == EDmrEnd::confirmed);
}

// the response was lost: the TMS acknowledgement says it as well, one of another text does not
static void TmsAckAlone()
{
	SAir a;
	a.x.Send(motorola, TEXT, a.Time());
	a.Run(3000);
	auto other = a.Out(0);
	other.text.number ^= 1;
	a.AckText(other);
	a.Run(10);
	CHECK(a.ends.empty());
	a.AckText(a.Out(0));
	a.Run(20000);
	CHECK(a.ends.size() == 1 && End(a).second == EDmrEnd::confirmed);
	CHECK(a.Texts() == 1);
	// each got its response
	CHECK(std::count_if(a.out.begin(), a.out.end(), [](const SOut &o) { return o.msg.IsResponse(); }) >= 1);
}

static void Nacks()
{
	SAir a;
	a.x.Send(motorola, TEXT, a.Time());
	a.Run(2000);
	a.Respond(a.Out(0), kDmrNackFinal);
	a.Run(20000);
	CHECK(a.out.size() == 1 && a.ends.size() == 1 && End(a).second == EDmrEnd::refused && !a.x.IsBusy());
	// damaged: another try, at its time
	SAir b;
	b.x.Send(motorola, TEXT, b.Time());
	b.Run(2000);
	b.Respond(b.Out(0), kDmrNackCrc);
	b.Run(5000);
	CHECK(b.out.size() == 2 && b.ends.empty());
}

// one part after another, each once its TMS acknowledgement is through, or did not come
static void Parts()
{
	SAir a;
	const std::string text = std::string(300, 'x') + "y";
	CHECK(a.x.Send(motorola, text, a.Time()));
	std::string got;
	for (size_t i = 0; i < 3; i++)
	{
		a.Run(2500);
		CHECK(a.Texts() == i + 1);
		const auto o = a.Out(a.out.size() - 1);
		got += o.text.utf8;
		CHECK(o.text.number == ((a.Out(0).text.number + i) & 0x7F));
		a.Respond(o, kDmrAck);
		a.Run(1000);
		CHECK(a.Texts() == i + 1);
		CHECK(a.ends.size() == (2 == i ? 1 : 0));
		if (1 == i)		// lost
		{
			a.Run(3900);
			CHECK(a.Texts() == i + 1);
			a.Run(200);
			CHECK(a.x.IsBusy());
			continue;
		}
		a.AckText(o);
		const int at = a.now;
		a.Run(2600);
		if (0 == i)
		{
			CHECK(a.out.size() == 3 && a.Out(1).msg.IsResponse() && a.Out(1).begin - at < 100);
			CHECK(a.Out(2).begin - a.Out(1).end >= 1500);
		}
	}
	CHECK(got == text && !a.x.IsBusy());
	CHECK(a.x.Part() == 3 && a.x.Parts() == 3);
	// one that is not confirmed ends it
	SAir b;
	b.x.Send(standard, text, b.Time());
	b.Run(60000);
	CHECK(b.out.size() == 3 && b.ends.size() == 1 && End(b).second == EDmrEnd::unconfirmed && !b.x.IsBusy());
	CHECK(b.x.Part() == 1 && b.x.Parts() == 3);
	SAir c;
	c.x.Send(standard, text, c.Time());
	c.Run(2500);
	c.Respond(c.Out(0), kDmrAck);
	c.Run(60000);
	CHECK(c.out.size() == 4 && c.ends.size() == 1 && c.x.Part() == 2 && c.x.Parts() == 3);
}

static void NothingToSend()
{
	SAir a;
	CHECK(!a.x.Send(motorola, "", a.Time()) && !a.x.IsBusy());
	a.Run(1000);
	CHECK(a.out.empty() && a.ends.empty());
}

// the response at once, the TMS acknowledgement 1.5 s after it, both only for a text handed over
static void Answered()
{
	SAir a;
	const auto msg = Written(motorola, TEXT, 126);
	CHECK(EDmrGot::text == a.Radio(EncodeDmrMessage(msg, 1, 0)));
	CHECK(a.x.Text().utf8 == TEXT && a.x.TextFormat() == motorola && !a.x.IsBusy());
	a.Run(3000);
	CHECK(a.out.empty());
	const int at = a.now;
	a.x.Accept(a.Time());
	CHECK(a.x.IsBusy());
	a.Run(6000);
	CHECK(a.out.size() == 2);
	CHECK(IsResponse(a.Out(0), kDmrAck, msg) && a.Out(0).begin - at < 100);
	const auto tms = a.Out(1);
	CHECK(tms.preambles == 1 && tms.format == motorola && tms.text.isAck && tms.text.number == 126);
	CHECK(tms.msg.confirmed && tms.msg.src == STATION && tms.msg.dst == RADIO);
	// from the end on the air, the hotspot's preambles counted
	CHECK(tms.begin - a.Out(0).end >= 1500 + 840 && tms.begin - a.Out(0).end < 2500);
	// the radio's response to it says nothing, and is waited for
	CHECK(!a.x.IsBusy() && a.x.IsListening(a.Time()));
	CHECK(EDmrGot::nothing == a.Respond(tms, kDmrAck));
	CHECK(!a.x.IsListening(a.Time()));
	a.Run(10000);
	CHECK(a.out.size() == 2 && a.ends.empty() && !a.x.IsBusy());
}

static void AnsweredAsWanted()
{
	// the standard's: the response alone
	SAir a;
	CHECK(EDmrGot::text == a.Radio(EncodeDmrMessage(Written(standard, TEXT, 3), 1, 0)));
	CHECK(a.x.TextFormat() == standard);
	a.x.Accept(a.Time());
	a.Run(6000);
	CHECK(a.out.size() == 1 && a.Out(0).msg.IsResponse() && !a.x.IsListening(a.Time()));
	// unconfirmed: none, but the TMS acknowledgement, 1.5 s after the text
	SAir b;
	auto msg = Written(motorola, TEXT, 3);
	msg.confirmed = msg.wantsAck = false;
	CHECK(EDmrGot::text == b.Radio(EncodeDmrMessage(msg, 1, 0)));
	b.x.Accept(b.Time());
	b.Run(6000);
	CHECK(b.out.size() == 1 && b.Out(0).text.isAck && b.Out(0).begin >= 1500 && b.x.IsListening(b.Time()));
	b.Run(6000);
	CHECK(!b.x.IsListening(b.Time()));	// it does not come
	SAir c;
	msg = Written(standard, TEXT, 3);
	msg.confirmed = msg.wantsAck = false;
	CHECK(EDmrGot::text == c.Radio(EncodeDmrMessage(msg, 1, 0)));
	c.x.Accept(c.Time());
	c.Run(6000);
	CHECK(c.out.empty() && !c.x.IsBusy());
}

// the same text within 30 s, with the same or another number: acknowledged, not delivered again
static void Repeats()
{
	SAir a;
	a.Radio(EncodeDmrMessage(Written(motorola, TEXT, 3), 1, 0));
	a.x.Accept(a.Time());
	a.Run(6000);
	CHECK(EDmrGot::repeat == a.Radio(EncodeDmrMessage(Written(motorola, TEXT, 4), 1, 0)));
	a.Run(6000);
	CHECK(a.out.size() == 4 && a.Out(3).text.isAck && a.Out(3).text.number == 4);
	CHECK(EDmrGot::text == a.Radio(EncodeDmrMessage(Written(motorola, "other", 5), 1, 0)));
	a.x.Accept(a.Time());
	a.Run(6000);
	CHECK(EDmrGot::repeat == a.Radio(EncodeDmrMessage(Written(motorola, TEXT, 6), 1, 0)));
	a.Run(12100);
	CHECK(!a.x.IsOver(a.Time()));
	CHECK(EDmrGot::text == a.Radio(EncodeDmrMessage(Written(motorola, TEXT, 7), 1, 0)));
	a.Run(12000);
	CHECK(a.x.IsOver(a.Time()));
	// one that was not handed over is no repeat
	CHECK(EDmrGot::text == a.Radio(EncodeDmrMessage(Written(motorola, TEXT, 7), 1, 0)));
}

// the radio did not hear the response and repeats at once: the acknowledgement of the first is not sent beside
static void RepeatBeforeTheAck()
{
	SAir a;
	a.Radio(EncodeDmrMessage(Written(motorola, TEXT, 3), 1, 0));
	a.x.Accept(a.Time());
	a.Run(1000);
	CHECK(EDmrGot::repeat == a.Radio(EncodeDmrMessage(Written(motorola, TEXT, 3), 1, 0)));
	a.Run(8000);
	CHECK(a.out.size() == 3 && a.Out(0).msg.IsResponse() && a.Out(1).msg.IsResponse() && a.Out(2).text.isAck);
}

static void Damaged()
{
	const auto msg = Written(motorola, TEXT, 3);
	const auto bursts = EncodeDmrMessage(msg, 1, 0);
	for (size_t lost = 1; lost < bursts.size(); lost++)
	{
		SAir a;
		CHECK(EDmrGot::damaged == a.Radio(bursts, lost));
		a.Run(5000);
		CHECK(a.out.size() == 1 && IsResponse(a.Out(0), kDmrNackCrc, msg));
		CHECK(EDmrGot::text == a.Radio(bursts));
	}
	// without its header: nothing is known of it
	SAir a;
	CHECK(EDmrGot::damaged == a.Radio(bursts, 0));
	// unconfirmed
	auto plain = msg;
	plain.confirmed = plain.wantsAck = false;
	CHECK(EDmrGot::damaged == a.Radio(EncodeDmrMessage(plain, 1, 0), 2));
	a.Run(5000);
	CHECK(a.out.empty() && !a.x.IsBusy());
}

static void Unknown()
{
	SAir a;
	auto msg = Written(motorola, TEXT, 3);
	msg.data[22] ^= 1;		// another UDP port
	CHECK(EDmrGot::unknown == a.Radio(EncodeDmrMessage(msg, 1, 0)));
	CHECK(a.x.Text().port == (4007 ^ 256));
	msg = Written(motorola, TEXT, 3);
	msg.sap = 9;
	CHECK(EDmrGot::unknown == a.Radio(EncodeDmrMessage(msg, 1, 0)));
	a.Run(5000);
	CHECK(a.out.empty());
}

// a text to the radio and one of it at the same time: both are told, one packet after the other
static void Both()
{
	SAir a;
	a.x.Send(motorola, TEXT, a.Time());
	a.Run(300);
	a.talks = true;
	a.Run(1000);
	CHECK(EDmrGot::text == a.Radio(EncodeDmrMessage(Written(motorola, "answer", 3), 1, 0)));
	a.x.Accept(a.Time());
	a.talks = false;
	a.Run(5000);
	CHECK(a.out.size() == 3 && a.Out(0).text.utf8 == TEXT && a.Out(1).msg.IsResponse() && a.Out(2).text.isAck);
	a.Respond(a.Out(0), kDmrAck);
	a.Run(100);
	CHECK(a.ends.size() == 1 && End(a).second == EDmrEnd::confirmed);
}

// what the caller asks: whether the text has its end, whether something is to be sent
static void States()
{
	SAir a;
	CHECK(!a.x.IsUnderWay() && !a.x.IsWaiting());
	a.x.Send(motorola, TEXT, a.Time());
	CHECK(a.x.IsUnderWay() && !a.x.IsWaiting());
	a.Run(3000);
	CHECK(a.out.size() == 1 && a.x.IsUnderWay() && a.x.IsWaiting());
	a.Run(5000);
	CHECK(a.out.size() == 2 && a.x.IsUnderWay());		// again
	// the response to it: it has ended, its TMS acknowledgement is still waited for
	a.Respond(a.Out(1), kDmrAck);
	a.Run(100);
	CHECK(a.ends.size() == 1 && a.x.HasText() && !a.x.IsUnderWay() && a.x.IsWaiting());
	// the radio writes itself: it gets its response and acknowledgement
	CHECK(EDmrGot::text == a.Radio(EncodeDmrMessage(Written(motorola, "answer", 3), 1, 0)));
	a.x.Accept(a.Time());
	CHECK(!a.x.IsUnderWay() && !a.x.IsWaiting());
	a.x.Stop();
	CHECK(!a.x.IsBusy() && !a.x.IsUnderWay() && !a.x.IsWaiting());
}

// whatever comes: no crash, no text twice at once, and never faster than the slot (Run)
static void Random()
{
	std::srand(1);
	SAir a;
	for (int i = 0; i < 20000; i++)
	{
		switch (std::rand() % 8)
		{
		case 0: if (!a.x.HasText()) a.x.Send(std::rand() % 2 ? motorola : standard, std::string(std::rand() % 400, 'z'), a.Time()); break;
		case 1: if (!a.out.empty()) a.Respond(a.out[std::rand() % a.out.size()], uint8_t(std::rand())); break;
		case 2: if (!a.out.empty()) a.AckText(a.out[std::rand() % a.out.size()]); break;
		case 3:
		case 4:
		{
			const auto bursts = EncodeDmrMessage(Written(std::rand() % 2 ? motorola : standard, std::string(1 + std::rand() % 140, 'a' + std::rand() % 3), uint16_t(std::rand())), 1, 0);
			if (EDmrGot::text == a.Radio(bursts, std::rand() % (2 * bursts.size())))
				a.x.Accept(a.Time());
			break;
		}
		default: a.talks = !(std::rand() % 4);
		}
		a.Run(10 * (std::rand() % 100));
		if (a.out.size() > 50)
			a.out.erase(a.out.begin(), a.out.begin() + 40);
	}
	a.talks = false;
	a.Run(200000);
	CHECK(!a.x.IsBusy() && a.x.IsOver(a.Time()));
}

int main()
{
	Sent();
	Hytera();
	StandardIsOverWithTheResponse();
	NotConfirmed();
	LateResponse();
	TmsAckAlone();
	Nacks();
	Parts();
	NothingToSend();
	Answered();
	AnsweredAsWanted();
	Repeats();
	RepeatBeforeTheAck();
	Damaged();
	Unknown();
	Both();
	States();
	Random();
	if (g_Failures)
		return 1;
	std::printf("t_dmr_exchange ok\n");
	return 0;
}
