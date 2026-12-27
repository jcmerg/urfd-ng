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
	// every transmission between them keeps it
	t.Reached(B, {2, 2, false}, A, {5, 0, false}, t0 + min(10));
	p = t.Find(B, A, t0 + min(19));
	CHECK(p && p->client == 5);
	p = t.Find(B, A, t0 + min(21));
	CHECK(p && p->client == 1);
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
	CHECK(PrivateLabel(PrivateCode(0)) == "p1");
	CHECK(PrivateLabel(PrivateCode(25)) == "p26");
	CHECK(ModuleLabel(PrivateCode(1)) == "p2");
	CHECK(ModuleLabel('B') == "B");
}

int main()
{
	Moves();
	LinkNeverReplacesLocal();
	Expires();
	ReplyGoesBack();
	ReplyOff();
	ClientGone();
	Callsigns();
	HeardIds();
	Codes();
	return g_Failures ? 1 : 0;
}
