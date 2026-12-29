// t_station_table -- the location table (StationTable.h) and the private channel codes (PrivateCode.h)

#include <chrono>
#include <cstdio>
#include "PrivateCode.h"
#include "StationTable.h"
#include "check.h"

using min = std::chrono::minutes;

static const PrivateClock::time_point t0 = PrivateClock::time_point(std::chrono::hours(1000));
static const SStationId A{1234001, ""};
static const SStationId B{1234002, ""};
static const SStationId M{0, "N0CALL"};

static void Moves()
{
	CStationTable t;
	t.Heard(A, {1, 1, false}, t0);
	t.Heard(A, {2, 2, false}, t0 + min(1));
	const auto p = t.Find(B, A, t0 + min(2));
	CHECK(p && p->client == 2 && p->slot == 2);
}

static void LinkNeverReplacesLocal()
{
	CStationTable t;
	t.Heard(A, {1, 1, false}, t0);
	t.Heard(A, {9, 0, true}, t0 + min(1));
	auto p = t.Find(B, A, t0 + min(2));
	CHECK(p && p->client == 1 && !p->link);
	// the local entry has run out: the link takes over
	t.Heard(A, {9, 0, true}, t0 + min(1441));
	p = t.Find(B, A, t0 + min(1441));
	CHECK(p && p->client == 9 && p->link);
}

// without links: a place on one does not count, a conversation does
static void WithoutLinks()
{
	CStationTable t;
	t.Heard(A, {9, 2, true}, t0);
	CHECK(t.Find(B, A, t0 + min(1), true).has_value());
	CHECK(!t.Find(B, A, t0 + min(1), false).has_value());
	t.Reached(B, {1, 2, false}, A, {9, 2, true}, t0 + min(1));
	const auto p = t.Find(B, A, t0 + min(2), false);
	CHECK(p && p->client == 9);
}

static void Expires()
{
	CStationTable t;
	t.Heard(A, {1, 1, false}, t0);
	CHECK(t.Find(B, A, t0 + min(1439)).has_value());
	CHECK(!t.Find(B, A, t0 + min(1441)).has_value());
	t.SetTimeouts(5, 10);
	CHECK(t.Find(B, A, t0 + min(4)).has_value());
	CHECK(!t.Find(B, A, t0 + min(6)).has_value());
}

static void ReplyGoesBack()
{
	CStationTable t;
	t.Heard(A, {1, 1, false}, t0);
	t.Reached(A, {5, 0, false}, B, {2, 2, false}, t0 + min(1));
	auto p = t.Find(B, A, t0 + min(2));
	CHECK(p && p->client == 5);
	p = t.Find(M, A, t0 + min(2));
	CHECK(p && p->client == 1);
	// the caller finds its target where the call went
	p = t.Find(A, B, t0 + min(2));
	CHECK(p && p->client == 2 && p->slot == 2);
	// the time for the answer runs out
	p = t.Find(B, A, t0 + min(12));
	CHECK(p && p->client == 1);
	// each one's own transmissions keep the way to it, not the way to the other
	t.Reached(B, {2, 2, false}, A, {5, 0, false}, t0 + min(10));
	CHECK(t.Find(A, B, t0 + min(19)).has_value());
	CHECK(!t.Find(A, B, t0 + min(21)).has_value());
	p = t.Find(B, A, t0 + min(12));
	CHECK(p && p->client == 1);
}

// A calls again and again while B, who does not answer, was heard elsewhere
static void RetriesFindTheNewPlace()
{
	CStationTable t;
	const SStationPlace a{5, 0, false}, old{2, 2, false}, place{3, 1, false};
	t.Heard(B, old, t0);
	t.Reached(A, a, B, old, t0);
	t.Heard(B, place, t0 + min(1));
	auto p = t.Find(A, B, t0 + min(9));
	CHECK(p && p->client == 2);
	t.Reached(A, a, B, *p, t0 + min(9));
	// this one ends after the time is over: that does not make the old place anew
	t.Ended(A, a, B, *p, t0 + min(11));
	p = t.Find(A, B, t0 + min(18));
	CHECK(p && p->client == 3);
	t.Reached(A, a, B, *p, t0 + min(18));
	p = t.Find(A, B, t0 + min(19));
	CHECK(p && p->client == 3);
	// the answer still finds A, from the end of its last call on
	p = t.Find(B, A, t0 + min(27));
	CHECK(p && p->client == 5);
	// another place replaces the entry at once
	t.Reached(A, a, B, old, t0 + min(20));
	p = t.Find(A, B, t0 + min(29));
	CHECK(p && p->client == 2);
}

static void ReplyOff()
{
	CStationTable t;
	t.SetTimeouts(1440, 0);
	t.Heard(A, {1, 1, false}, t0);
	t.Reached(A, {5, 0, false}, B, {2, 2, false}, t0);
	const auto p = t.Find(B, A, t0 + min(1));
	CHECK(p && p->client == 1);
}

static void ClientGone()
{
	CStationTable t;
	t.Heard(A, {1, 1, false}, t0);
	t.Reached(A, {5, 0, false}, B, {2, 2, false}, t0);
	t.ClientGone(5);
	auto p = t.Find(B, A, t0 + min(1));
	CHECK(p && p->client == 1);
	// the other client of a conversation ends it as well
	t.Reached(A, {5, 0, false}, B, {2, 2, false}, t0);
	t.ClientGone(2);
	p = t.Find(B, A, t0 + min(1));
	CHECK(p && p->client == 1);
	t.ClientGone(1);
	CHECK(!t.Find(B, A, t0 + min(1)).has_value());
}

static void Callsigns()
{
	CStationTable t;
	t.Heard(M, {3, 0, false}, t0);
	const auto p = t.Find(A, M, t0 + min(1));
	CHECK(p && p->client == 3);
	CHECK(!t.Find(M, A, t0 + min(1)).has_value());
	t.Purge(t0 + min(2000));
	CHECK(!t.Find(A, M, t0 + min(2000)).has_value());
}

static void HeardIds()
{
	CStationTable t;
	t.Heard(A, {1, 1, false}, t0);
	t.Heard(B, {2, 2, false}, t0 + min(2));
	t.Heard(M, {3, 0, false}, t0 + min(3));
	const uint32_t C = 1234003;
	t.Heard({C, ""}, {1, 2, false}, t0 + min(1));
	// DMR IDs only, the one heard last first
	CHECK((t.HeardIds(0, t0 + min(4)) == std::vector<uint32_t>{ B.dmrid, C, A.dmrid }));
	// of one client
	CHECK((t.HeardIds(1, t0 + min(4)) == std::vector<uint32_t>{ C, A.dmrid }));
	// not those run out
	CHECK((t.HeardIds(0, t0 + min(1441)) == std::vector<uint32_t>{ B.dmrid }));
}

static void Codes()
{
	for (int n = 0; n < kMaxPrivate; n++) {
		const char c = PrivateCode(n);
		CHECK(IsPrivateCode(c));
		CHECK(PrivateIndex(c) == n);
		char s = PrivateStandbyCode(c);
		CHECK(!IsPrivateCode(s));
		CHECK(FromPrivateStandby(s));
		CHECK(s == c);
		char d = c;
		CHECK(!FromPrivateStandby(d));
	}
	CHECK(!IsPrivateCode('A'));
	CHECK(!IsPrivateCode('a'));
	CHECK(!IsPrivateCode(char(0xBA)));
	CHECK(!IsPrivateCode(char(0x9F)));
	CHECK(PrivateIndex('A') == -1);
	CHECK(PrivateLabel(PrivateCode(0)) == "P1");
	CHECK(PrivateLabel(PrivateCode(25)) == "P26");
	CHECK(ModuleLabel(PrivateCode(1)) == "P2");
	CHECK(ModuleLabel('B') == "B");
}

// the channel of a conversation: that of its first call, until ReplyTimeout after its last transmission
static void Channels()
{
	const uint64_t AB = 11, AC = 12;
	const SStationPlace a{1, 2, false}, b{2, 2, false}, c{3, 0, false};
	CStationTable t;
	CHECK(t.Channel(AB, t0) == -1 && !t.IsKept(0, t0));
	// a message has none to keep
	t.KeepChannel(AB, -1, a, b, t0);
	CHECK(t.Channel(AB, t0) == -1);
	t.KeepChannel(AB, 0, a, b, t0);
	t.KeepChannel(AC, 1, a, c, t0);
	CHECK(t.Channel(AB, t0) == 0 && t.Channel(AC, t0) == 1 && t.IsKept(0, t0) && t.IsKept(1, t0) && !t.IsKept(2, t0));
	// a call that went elsewhere does not change it, nor does a message; both keep it longer
	t.KeepChannel(AB, 5, b, a, t0 + min(9));
	CHECK(t.Channel(AB, t0 + min(18)) == 0 && !t.IsKept(5, t0 + min(9)));
	t.KeepChannel(AB, -1, b, a, t0 + min(18));
	CHECK(t.Channel(AB, t0 + min(27)) == 0);
	CHECK(t.Channel(AC, t0 + min(10)) == -1 && !t.IsKept(1, t0 + min(10)));
	// over: the next call is a first one
	t.KeepChannel(AB, 3, a, b, t0 + min(28));
	CHECK(t.Channel(AB, t0 + min(28)) == 3);
	t.Purge(t0 + min(37));
	CHECK(t.Channel(AB, t0 + min(37)) == 3);
	t.ClientGone(3);
	CHECK(t.Channel(AB, t0 + min(37)) == 3);
	t.ClientGone(2);
	CHECK(t.Channel(AB, t0 + min(37)) == -1);
	t.KeepChannel(AB, 3, a, b, t0);
	t.Forget();
	CHECK(t.Channel(AB, t0) == -1);
	t.SetTimeouts(1440, 0);
	t.KeepChannel(AB, 3, a, b, t0);
	CHECK(t.Channel(AB, t0) == -1);
}

// the format a radio reads
static void Formats()
{
	const auto unknown = EDmrTextFormat::unknown, standard = EDmrTextFormat::standard, motorola = EDmrTextFormat::motorola;
	CStationTable t;
	CHECK(t.TextFormat(1234001) == unknown);
	t.Wrote(1234001, motorola);
	t.Wrote(1234001, standard);
	CHECK(t.TextFormat(1234001) == standard && t.TextFormat(1234002) == unknown);
	// one that registered, until it writes; not against what it wrote
	t.Registered(1234001);
	t.Registered(1234002);
	CHECK(t.TextFormat(1234001) == standard && t.TextFormat(1234002) == motorola);
	t.Wrote(1234002, standard);
	t.Registered(1234002);
	CHECK(t.TextFormat(1234002) == standard);
	// nothing of the places ends it
	t.ClientGone(1);
	t.Purge(t0 + min(100000));
	t.Forget();
	CHECK(t.TextFormat(1234001) == standard);
	// the one set for it wins
	t.SetFormats({ { 1234001, motorola }, { 1234003, standard } });
	t.Wrote(1234003, motorola);
	CHECK(t.TextFormat(1234001) == motorola && t.TextFormat(1234003) == standard);
	t.SetFormats({});
	CHECK(t.TextFormat(1234001) == standard && t.TextFormat(1234003) == motorola);
	// with its ports, which go with the format
	t.Wrote(1234001, { EDmrTextFormat::hytera, 4100, 4200 });
	const auto f = t.TextFormat(1234001);
	CHECK(f == EDmrTextFormat::hytera && f.radioPort == 4100 && f.port == 4200);
	t.Wrote(1234001, standard);
	CHECK(t.TextFormat(1234001).port == 0);
}

// the oldest goes first, writing again makes it new
static void FormatsOldestGoes()
{
	CStationTable t;
	for (uint32_t id = 1; id <= CStationTable::kMaxFormats; id++)
		t.Wrote(id, EDmrTextFormat::standard);
	t.Wrote(1, EDmrTextFormat::motorola);
	t.Wrote(20000, EDmrTextFormat::standard);
	CHECK(t.TextFormat(1) == EDmrTextFormat::motorola && t.TextFormat(2) == EDmrTextFormat::unknown);
	CHECK(t.TextFormat(3) == EDmrTextFormat::standard && t.TextFormat(20000) == EDmrTextFormat::standard);
}

int main()
{
	Channels();
	Formats();
	FormatsOldestGoes();
	Moves();
	LinkNeverReplacesLocal();
	WithoutLinks();
	Expires();
	ReplyGoesBack();
	RetriesFindTheNewPlace();
	ReplyOff();
	ClientGone();
	Callsigns();
	HeardIds();
	Codes();
	return g_Failures ? 1 : 0;
}
