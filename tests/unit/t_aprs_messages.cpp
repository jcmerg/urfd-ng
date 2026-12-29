// Text messages between radios and stations on APRS: how one is written, what goes out and comes
// in as packets, acknowledgements, tries and what comes twice (AprsMessages.h)

#include <string>
#include <vector>

#include "AprsMessages.h"
#include "check.h"

static constexpr uint32_t ID = 1234001;
static const int g_Protocols[2] = {};
static const void *const P = &g_Protocols[0], *const Q = &g_Protocols[1];
static const std::string ME = "N0CALL-7", HIM = "N0CALL-9";
using Lines = std::vector<std::string>;

static std::string From(const std::string &src, const std::string &to, const std::string &text)
{
	return src + ">APRS,TCPIP*,qAC,T2TEST::" + to + std::string(9 - to.size(), ' ') + ":" + text;
}
static std::string Ours(const std::string &to, const std::string &text)
{
	return ME + ">APURFD,TCPIP*::" + to + std::string(9 - to.size(), ' ') + ":" + text;
}

static void Written()
{
	CAprsMessages m(41);
	const auto say = [&](const std::string &t) { return m.Send(ID, ME, t, 0).value_or("(none)"); };
	for (const char *t : { "", "Hello", "hello there", "wxbot rain", "N0CALL-123 x", "12345 x", "N0CALLXYZ1 x", "N0-CALL-1 x", "A1 x", "N0CALL- x" })
		CHECK("(none)" == say(t));
	CHECK("No text for N0CALL-9" == say("n0call-9 "));
	CHECK(m.Send(ID, "", "N0CALL-9 x", 0)->find("off") != std::string::npos && !m.Send(ID, "", "Hello you", 0));
	CHECK(m.Due(0).empty());

	CHECK("" == say(" n0call-9:  Gr\xC3\xBC\xC3\x9F" "e {1|2} \xE2\x82\xAC "));
	CHECK((Lines { Ours(HIM, "Gruesse ?1?2} ?{42") }) == m.Due(0));
	CHECK("" == say("WXBOT rain"));
	CHECK((Lines { Ours("WXBOT", "rain{43") }) == m.Due(0));

	// long: in parts between words, a word that is too long is cut
	const std::string word(40, 'a');
	CHECK("" == say("N0CALL-9 " + word + " " + word + " " + std::string(60, 'b')));
	CHECK((Lines { Ours(HIM, word + "{44"), Ours(HIM, word + "{45"), Ours(HIM, std::string(60, 'b') + "{46") }) == m.Due(0));
	CHECK(0 == say("N0CALL-9 " + std::string(202, 'c')).find("Too long"));
	CAprsMessages n(99998);
	CHECK("" == *n.Send(ID, ME, "N0CALL-9 " + std::string(201, 'c'), 0));
	const auto due = n.Due(0);
	CHECK(3 == due.size() && Ours(HIM, std::string(67, 'c') + "{99999") == due[0] && Ours(HIM, std::string(67, 'c') + "{1") == due[1]);
}

static void Tries()
{
	CAprsMessages m;
	m.Send(ID, ME, "N0CALL-9 one", 0);
	Lines all;
	int64_t last = 0;
	for (int64_t t = 0; t < 2000; t++)
		for (const auto &l : m.Due(t))
		{
			all.push_back(l);
			last = t;
		}
	CHECK(4 == all.size() && 210 == last && Ours(HIM, "one{1") == all[3]);

	// acknowledged by the right one
	m.Send(ID, ME, "N0CALL-9 two", 3000);
	CHECK(1 == m.Due(3000).size());
	m.Line(From("N0CALL-8", ME, "ack2"), 3001);
	m.Line(From(HIM, "N0CALL-6", "ack2"), 3001);
	m.Line(From(HIM, ME, "ack3"), 3001);
	CHECK(1 == m.Due(3030).size());
	m.Line(From(HIM, ME, "ack2\r"), 3031);
	CHECK(m.Due(4000).empty());
	// refused, and with a message of his
	m.Send(ID, ME, "N0CALL-9 three", 5000);
	m.Line(From(HIM, ME, "rej3"), 5001);
	m.Send(ID, ME, "N0CALL-9 four", 5000);
	m.Line(From(HIM, ME, "well{AB}4"), 5001);
	CHECK(m.Due(5002).empty());

	for (int i = 0; i < 10; i++)
		CHECK("" == *m.Send(ID, ME, "N0CALL-9 again", 6000));
	CHECK("Too many messages wait" == *m.Send(ID, ME, "N0CALL-9 again", 6000) && "" == *m.Send(ID + 1, HIM, "N0CALL-1 x", 6000));
}

static void Received()
{
	CAprsMessages m;
	m.Line(From(HIM, ME, "early{1"), 0);
	CHECK(!m.Take(P, ID, 0) && "" == m.Filter(0));
	m.Here(P, ID, ME, 0);
	m.Here(P, ID + 1, "N0CALL", 0);
	CHECK("g/N0CALL-7/N0CALL" == m.Filter(0));
	for (const char *l : { "", "# comment", "N0CALL-9>APRS::N0CALL-7", "N0CALL-9>APRS:!4851.50N/00217.70E-", ">APRS::N0CALL-7 :x", "N0CALL-9", "N0CALL-9>APRS::N0CALL-7 :" })
		m.Line(l, 0);
	m.Line(From(HIM, "N0CALL-6", "not here{1"), 0);
	CHECK(!m.Take(P, ID, 0));

	m.Line(From(HIM, ME, "Hello \xFF{12\r"), 1);
	m.Line(From(HIM, ME, "Hello \xFF{12"), 2);
	auto t = m.Take(P, ID, 2);
	CHECK(t && HIM == t->from && "Hello ?" == t->text && !m.Take(P, ID, 2) && !m.Take(P, ID + 1, 2) && m.Due(2).empty());
	m.Done(t->key, true, 0);
	CHECK((Lines { Ours(HIM, "ack12") }) == m.Due(3) && m.Due(3).empty());
	// our acknowledgement was lost
	m.Line(From(HIM, ME, "Hello \xFF{12"), 30);
	CHECK(!m.Take(P, ID, 30) && (Lines { Ours(HIM, "ack12") }) == m.Due(30));

	// the radio did not have it: once more a minute later, three times at most, whatever the sender does
	const std::string gruesse = "Gr\xC3\xBC\xC3\x9F" "e";
	m.Line(From(HIM, ME, gruesse + "{MM}AA"), 40);
	t = m.Take(P, ID, 40);
	CHECK(t && gruesse == t->text);
	m.Done(t->key, false, 41);
	m.Line(From(HIM, ME, gruesse + "{MM}AA"), 45);
	CHECK(m.Due(50).empty() && !m.Take(P, ID, 100));
	t = m.Take(P, ID, 101);
	CHECK(t);
	m.Done(t->key, true, 102);
	CHECK((Lines { Ours(HIM, "ackMM}AA") }) == m.Due(102));
	m.Line(From(HIM, ME, "never{77"), 103);
	int tries = 0;
	for (int64_t now = 103; now < 600; now++)
		if ((t = m.Take(P, ID, now)))
		{
			tries++;
			m.Done(t->key, false, now);
		}
	CHECK(3 == tries && m.Due(600).empty());

	// without a number; a word that begins like an acknowledgement
	m.Line(From(HIM, ME, "acknowledged"), 599);
	t = m.Take(P, ID, 599);
	CHECK(t && "acknowledged" == t->text);
	m.Done(t->key, true, 0);
	CHECK(m.Due(599).empty());

	// nobody asks for it any more; the radio is gone
	m.Line(From(HIM, ME, "late{5"), 100);
	CHECK(!m.Take(P, ID, 700));
	CHECK("" == m.Filter(700));
	m.Here(P, ID, ME, 800);
	m.Gone(P, ID);
	m.Line(From(HIM, ME, "off{6"), 800);
	CHECK(!m.Take(P, ID, 800));

	// at most ten wait for a radio
	m.Here(P, ID, ME, 900);
	for (int i = 0; i < 20; i++)
		m.Line(From(HIM, ME, "x{" + std::to_string(i)), 900);
	int n = 0;
	while (m.Take(P, ID, 900))
		n++;
	CHECK(10 == n);
}

static void Here()
{
	// both at this reflector: the server would not send it back
	CAprsMessages m;
	m.Here(P, ID, ME, 0);
	m.Here(P, ID + 1, HIM, 0);
	CHECK("" == *m.Send(ID, ME, "N0CALL-9 Hello", 0) && m.Due(0).empty());
	const auto t = m.Take(P, ID + 1, 0);
	CHECK(t && ME == t->from && "Hello" == t->text);
	m.Done(t->key, true, 0);
	CHECK(m.Due(1).empty());
	// the same again is no repeat, and it waits when the radio does not have it
	CHECK("" == *m.Send(ID, ME, "N0CALL-9 Hello", 2));
	const auto again = m.Take(P, ID + 1, 2);
	CHECK(again);
	m.Done(again->key, false, 3);
	CHECK(!m.Take(P, ID + 1, 4) && m.Take(P, ID + 1, 63));
	for (int i = 0; i < 9; i++)
		CHECK("" == *m.Send(ID, ME, "N0CALL-9 Hello", 64));
	CHECK("Too many messages wait" == *m.Send(ID, ME, "N0CALL-9 Hello", 64));
	// after APRS OFF nothing goes out any more
	m.Send(ID, ME, "N0CALL-1 x", 64);
	m.Send(ID + 1, HIM, "N0CALL-1 x", 64);
	m.Cancel(ID);
	CHECK(1 == m.Due(64).size());
	m.Cancel(ID + 1);
	// two radios of his, one ID at another protocol: both get it, one acknowledgement
	m.Here(P, ID + 2, ME, 5);
	m.Here(Q, ID, ME, 5);
	m.Line(From("N0CALL-1", ME, "x{1"), 6);
	const auto a = m.Take(P, ID, 6), b = m.Take(P, ID + 2, 6), c = m.Take(Q, ID, 6);
	CHECK(a && b && c);
	m.Done(a->key, false, 0);
	CHECK(m.Due(6).empty());
	m.Done(b->key, true, 0);
	m.Done(c->key, true, 0);
	CHECK((Lines { Ours("N0CALL-1", "ack1") }) == m.Due(6));
	m.Line(From("N0CALL-1", ME, "x{1"), 7);
	CHECK(!m.Take(P, ID, 7) && (Lines { Ours("N0CALL-1", "ack1") }) == m.Due(7));
	// a filter fits into a line
	for (uint32_t i = 0; i < 200; i++)
		m.Here(P, 2000000 + i, "N0C" + std::to_string(100 + i) + "-7", 6);
	CHECK(m.Filter(6).size() < 490);
}

int main()
{
	Written();
	Tries();
	Received();
	Here();
	std::printf("t_aprs_messages %s\n", g_Failures ? "FAILED" : "ok");
	return g_Failures ? 1 : 0;
}
