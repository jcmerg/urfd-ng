// t_access_rules -- which access rule counts for a station (AccessRules.h)

#include "AccessRules.h"
#include "check.h"

static SAccessRule Rule(const std::string &text)
{
	SAccessRule r;
	std::string err;
	if (!ParseAccessRule(text, r, err))
	{
		std::printf("rule \"%s\": %s\n", text.c_str(), err.c_str());
		g_Failures++;
	}
	return r;
}

static std::string Who(const CAccessRules &rules, uint32_t id, const std::string &call, const std::string &mode = "M17", char module = 'S', std::time_t now = 1000)
{
	const SAccessRule *r = rules.Find(SAccessWho{ id, call }, mode, module, now);
	return r ? r->who + "|" + r->mode + "|" + r->modules : "none";
}

static void WhoOrder()
{
	CAccessRules rules;
	rules.Add(Rule("*"));
	rules.Add(Rule("N0*"));
	rules.Add(Rule("N0C*"));
	rules.Add(Rule("1234*"));
	rules.Add(Rule("N0CALL"));
	rules.Add(Rule("1234567"));
	CHECK(6 == rules.Size());
	CHECK("1234567|*|*" == Who(rules, 1234567, ""));
	CHECK("N0CAL|*|*" == Who(rules, 1234567, "N0CALL"));	// both whole: the earlier rule
	CHECK("N0CAL|*|*" == Who(rules, 0, "N0CALL"));
	CHECK("N0CAL|*|*" == Who(rules, 0, "N0CAL"));	// as CCallsign shortens it
	CHECK("N0CAL|*|*" == Who(rules, 7654321, "N0CALL-7"));
	CHECK("N0C*|*|*" == Who(rules, 0, "N0CXX"));
	CHECK("N0*|*|*" == Who(rules, 0, "N0ABC"));
	CHECK("1234*|*|*" == Who(rules, 1234999, ""));
	CHECK("*|*|*" == Who(rules, 99, "DL1ABC"));
	CHECK("*|*|*" == Who(rules, 0, ""));
	CHECK("N0CAL|*|*" == Who(rules, 0, "n0call/p"));
	CHECK("N0CAL|*|*" == Who(rules, 0, "N0CALL.1"));
	CHECK("N0CAL|*|*" == Who(rules, 0, "N0CALL  "));
}

static void PatternAgainstIdAndCall()
{
	CAccessRules rules;
	rules.Add(Rule("N0*"));
	rules.Add(Rule("262*"));
	CHECK("262*|*|*" == Who(rules, 2621234, ""));
	CHECK("262*|*|*" == Who(rules, 2621234, "DL1ABC"));
	CHECK("262*|*|*" == Who(rules, 2621234, "N0CALL"));	// the longer pattern of the two
	CHECK("none" == Who(rules, 0, ""));
	CHECK("none" == Who(rules, 31, "DL1ABC"));
}

// 1234567 and 1234568 are N0CALL's, the database gives 1234568 for the callsign
static void SeveralIds()
{
	const auto who = [](const CAccessRules &rules, uint32_t id, const std::string &call, bool guessed)
	{
		const SAccessRule *r = rules.Find(SAccessWho{ id, call, guessed }, "M17", 'S', 1000, [&call](uint32_t i) { return call == "N0CALL" && (1234567 == i || 1234568 == i); });
		return r ? r->who : "none";
	};
	CAccessRules one;
	one.Add(Rule("*"));
	one.Add(Rule("1234*"));
	one.Add(Rule("1234567; talk=no"));
	CHECK("1234567" == who(one, 1234568, "N0CALL", true));	// a mode without IDs
	CHECK("1234567" == who(one, 0, "N0CALL", false));
	CHECK("1234567" == who(one, 1234568, "N0CALL", false));	// the person's other ID
	CHECK("1234*" == who(one, 1234569, "DL1ABC", false));
	CHECK("*" == who(one, 0, "", false));

	CAccessRules two;
	two.Add(Rule("1234567; talk=no"));
	two.Add(Rule("1234568"));
	CHECK("1234567" == who(two, 1234567, "N0CALL", false));	// sent: the rules stay apart
	CHECK("1234568" == who(two, 1234568, "N0CALL", false));
	CHECK("1234567" == who(two, 1234568, "N0CALL", true));	// not sent: the earlier one
	two.Add(Rule("N0CALL"));
	CHECK("N0CAL" == who(two, 1234568, "N0CALL", true));	// the callsign itself is more exact
	CHECK("1234568" == who(two, 1234568, "N0CALL", false));

	CAccessRules mode;	// who counts before mode, also for an ID by the callsign
	mode.Add(Rule("1234568; mode=M17"));
	mode.Add(Rule("1234567"));
	CHECK("1234567" == who(mode, 1234567, "N0CALL", false));
}

static void ModeAndModules()
{
	CAccessRules rules;
	rules.Add(Rule("N0CALL"));
	rules.Add(Rule("N0CALL; modules=ST"));
	rules.Add(Rule("N0CALL; mode=M17"));
	rules.Add(Rule("N0CALL; mode=DMR; modules=S"));
	rules.Add(Rule("N0CALL; mode=DMR; modules=A"));
	CHECK("N0CAL|*|ST" == Who(rules, 0, "N0CALL", "YSF", 'S'));
	CHECK("N0CAL|*|*" == Who(rules, 0, "N0CALL", "YSF", 'B'));
	CHECK("N0CAL|*|ST" == Who(rules, 0, "N0CALL", "YSF", 'T'));	// modules over *, when no mode is named
	CHECK("N0CAL|M17|*" == Who(rules, 0, "N0CALL", "M17", 'T'));	// a mode over modules
	CHECK("N0CAL|M17|*" == Who(rules, 0, "N0CALL", "m17", 'S'));
	CHECK("N0CAL|DMR|S" == Who(rules, 0, "N0CALL", "DMR", 'S'));
	CHECK("N0CAL|DMR|A" == Who(rules, 0, "N0CALL", "dmr", 'a'));
	CHECK("N0CAL|*|*" == Who(rules, 0, "N0CALL", "DMR", 'B'));
}

static void WhoBeatsMode()
{
	CAccessRules rules;
	rules.Add(Rule("*; mode=M17; modules=S"));
	rules.Add(Rule("N0CALL"));
	CHECK("N0CAL|*|*" == Who(rules, 0, "N0CALL", "M17", 'S'));
	CHECK("*|M17|S" == Who(rules, 0, "DL1ABC", "M17", 'S'));
}

static void Tie()
{
	CAccessRules rules;
	rules.Add(Rule("N0CALL; talk=no"));
	rules.Add(Rule("N0CALL; talk=ask"));
	const SAccessRule *r = rules.Find(SAccessWho{ 0, "N0CALL" }, "M17", 'S', 1000);
	CHECK(r && r->talk == EAccess::no);
}

static void Time()
{
	CAccessRules rules;
	rules.Add(Rule("N0CALL; talk=no; from=1970-01-01T00:20:00; until=1970-01-01 00:40:00"));
	rules.Add(Rule("*; listen=ask"));
	CHECK("*|*|*" == Who(rules, 0, "N0CALL", "M17", 'S', 1199));
	CHECK("N0CAL|*|*" == Who(rules, 0, "N0CALL", "M17", 'S', 1200));
	CHECK("N0CAL|*|*" == Who(rules, 0, "N0CALL", "M17", 'S', 2399));
	CHECK("*|*|*" == Who(rules, 0, "N0CALL", "M17", 'S', 2400));	// until is exclusive

	CAccessRules empty;
	CHECK("none" == Who(empty, 1, "N0CALL"));
	CHECK(0 == empty.Size());
}

static void Private()
{
	CAccessRules rules;
	rules.Add(Rule("*"));
	rules.Add(Rule("N0CALL; modules=AB"));
	rules.Add(Rule("DL1ABC; modules=S-"));
	rules.Add(Rule("DL2ABC; modules=-"));
	CHECK("*|*|*" == Who(rules, 0, "N0CALL", "DMR", '-'));
	CHECK("DL1ABC|*|S-" == Who(rules, 0, "DL1ABC", "DMR", '-'));
	CHECK("DL1ABC|*|S-" == Who(rules, 0, "DL1ABC", "DMR", 'S'));
	CHECK("*|*|*" == Who(rules, 0, "DL1ABC", "DMR", 'A'));
	CHECK("DL2ABC|*|-" == Who(rules, 0, "DL2ABC", "DMR", '-'));
}

static void Parse()
{
	SAccessRule r;
	std::string err;
	CHECK(ParseAccessRule("n0call; MODE=m17; Modules=st; listen=yes; talk=no; from=2027-01-01; until=2027-01-10T18:00", r, err));
	CHECK(r.who == "N0CALL" && r.mode == "m17" && r.modules == "ST");
	CHECK(r.listen == EAccess::yes && r.talk == EAccess::no);
	CHECK(r.from == 1798761600 && r.until == 1799604000);

	CHECK(ParseAccessRule("1234567", r, err));
	CHECK(r.who == "1234567" && r.mode == "*" && r.modules == "*" && r.from == 0 && r.until == 0);
	CHECK(r.listen == EAccess::yes && r.talk == EAccess::yes);

	CHECK(ParseAccessRule("  *  ;  talk = ask ", r, err));
	CHECK(r.who == "*" && r.talk == EAccess::ask);

	CHECK(ParseAccessRule("N0CALL; listen=no", r, err));
	CHECK(r.listen == EAccess::no && r.talk == EAccess::no);	// no listening, no talking
	CHECK(ParseAccessRule("N0CALL; listen=no; talk=yes", r, err));
	CHECK(r.talk == EAccess::no);
	CHECK(ParseAccessRule("*; modules=S; talk=login", r, err) && r.talk == EAccess::login && r.listen == EAccess::yes);
	CHECK(ParseAccessRule("*; listen=login", r, err) && r.listen == EAccess::login && r.talk == EAccess::login);
	// link: only its own rules, and they are for nobody else
	{
		CAccessRules set;
		CHECK(!set.HasLinks());
		for (const char *text : { "link; modules=P; listen=no", "Link; mode=URF,XLXPeer; talk=no", "link; mode=URF; modules=B", "link; modules=C; talk=no; until=1970-01-01T00:10", "*; talk=no" })
		{
			CHECK(ParseAccessRule(text, r, err));
			set.Add(r);
		}
		const auto on = [&set](const char *mode, char m, std::time_t now = 1000)
		{
			const auto *l = set.FindLink(mode, m, now);
			return !l ? std::string("none") : std::string(l->listen == EAccess::yes ? "l" : "") + (l->talk == EAccess::yes ? "t" : "");
		};
		CHECK(set.HasLinks() && set.Size() == 5);
		CHECK(on("DCSClient", 'P').empty() && on("DCSClient", 'A') == "none" && on("URF", 'A') == "l" && on("URF", 'B') == "lt");
		CHECK(on("URF", 'P') == "l");	// a mode over modules
		CHECK(on("DCSClient", 'C', 599) == "l" && on("DCSClient", 'C', 600) == "none");
		CHECK(set.Find(SAccessWho{ 0, "N0CALL" }, "M17", 'P', 1000)->who == "*");
		for (const char *text : { "link; ip=192.0.2.7", "link; listen=ask", "link; talk=login" })
			CHECK(!ParseAccessRule(text, r, err) && err == "link: no ip=, and listen and talk only yes or no");
	}
	// several modes
	{
		CAccessRules set;
		CHECK(ParseAccessRule("*; mode=DCS, dextra DPlus; talk=no", r, err));
		set.Add(r);
		const auto counts = [&set](const char *mode) { return nullptr != set.Find(SAccessWho{ 0, "N0CALL" }, mode, 'S', 1000); };
		CHECK(counts("DCS") && counts("DExtra") && counts("DPLUS") && !counts("DPl") && !counts("M17") && !counts(""));
		CHECK(!ParseAccessRule("*; mode=,", r, err) && err == "mode is empty");
	}
	// ip=: after who, before the mode; the smaller network wins
	{
		CAccessRules set;
		for (const char *text : { "*; talk=no", "*; ip=192.0.2.0/24", "*; ip=192.0.2.7; listen=no", "*; mode=M17; listen=login", "*; ip=2001:db8:1:2::/64", "N0CALL; talk=ask" })
		{
			CHECK(ParseAccessRule(text, r, err));
			set.Add(r);
		}
		const auto talk = [&set](const char *call, const char *mode, const char *ip) { return set.Find(SAccessWho{ 0, call }, mode, 'S', 1000, nullptr, ip)->talk; };
		CHECK(talk("N1CALL", "DCS", "192.0.2.8") == EAccess::yes);
		CHECK(talk("N1CALL", "M17", "192.0.2.8") == EAccess::yes);
		CHECK(talk("N1CALL", "M17", "::ffff:192.0.2.8") == EAccess::yes);
		CHECK(talk("N1CALL", "DCS", "192.0.2.7") == EAccess::no);
		CHECK(talk("N1CALL", "M17", "192.0.3.8") == EAccess::login);
		CHECK(talk("N1CALL", "DCS", "2001:db8:1:2:3::4") == EAccess::yes);
		CHECK(talk("N1CALL", "DCS", "2001:db8:1:3::4") == EAccess::no);
		CHECK(talk("N1CALL", "DCS", "") == EAccess::no);
		CHECK(talk("N0CALL", "DCS", "192.0.2.8") == EAccess::ask);
	}
	CHECK(ParseAccessRule("*; ip=192.0.2.128/25", r, err) && r.ip.bits == 121);
	for (const char *bad : { "", "192.0.2", "192.0.2.0/33", "192.0.2.0/", "2001:db8::/129", "example.org", "192.0.2.7,192.0.2.8" })
		CHECK(!ParseAccessRule(std::string("*; ip=") + bad, r, err) && AccessReason(err) == "ip is no address or network");
	CHECK(ParseAccessRule("*; listen=login; talk=no", r, err) && r.listen == EAccess::login && r.talk == EAccess::no);
	CHECK(ParseAccessRow({ "N0CALL", "", "S", "", "login", "", "", "" }, r, err) && r.talk == EAccess::login);
	CHECK(ParseAccessRule("N0CALL; listen=ask; talk=yes", r, err));
	CHECK(r.listen == EAccess::ask && r.talk == EAccess::yes);

	CHECK(ParseAccessRule("N0CALL; modules=*", r, err));
	CHECK(ParseAccessRule("N0CALL; modules=-", r, err));
}

static void Bad(const char *text)
{
	SAccessRule r;
	std::string err;
	CHECK(!ParseAccessRule(text, r, err));
	CHECK(!err.empty());
	if (err.empty())
		std::printf("  for \"%s\"\n", text);
}

static void Errors()
{
	Bad("");
	Bad("   ");
	Bad(";talk=no");
	Bad("N0 CALL");
	Bad("N0*CALL");
	Bad("*N0");
	Bad("N0CALL-7");
	Bad("123456789012");
	Bad("N0CALL; speed=3");
	Bad("N0CALL; talk");
	Bad("N0CALL; talk=maybe");
	Bad("N0CALL; listen=");
	Bad("N0CALL; mode=");
	Bad("N0CALL; modules=s1");
	Bad("N0CALL; modules=");
	Bad("N0CALL; from=yesterday");
	Bad("N0CALL; until=2027-13-01");
	Bad("N0CALL; until=2027-01-32");
	Bad("N0CALL; until=2027-01-10T25:00");
	Bad("N0CALL; until=2027-01-10T18:00:61");
}

static void ParseTime()
{
	std::time_t t = 7;
	CHECK(ParseAccessTime("1970-01-01", t) && t == 0);
	CHECK(ParseAccessTime("2027-01-10", t) && t == 1799539200);
	CHECK(ParseAccessTime("2027-01-10T18:00", t) && t == 1799604000);
	CHECK(ParseAccessTime("2027-01-10 18:00", t) && t == 1799604000);
	CHECK(ParseAccessTime("2027-01-10T18:00:30", t) && t == 1799604030);
	CHECK(ParseAccessTime("2028-02-29T00:00", t) && t == 1835395200);
	CHECK(!ParseAccessTime("2027-02-29", t));
	CHECK(!ParseAccessTime("2027-01-10T18", t));
	CHECK(!ParseAccessTime("2027-01-10T18:00Z", t));
	CHECK(!ParseAccessTime("27-01-10", t));
	CHECK(!ParseAccessTime("", t));
}

// a row of the rules' table
static void Row()
{
	SAccessRule r;
	std::string err;
	CHECK(ParseAccessRow({ " n0call ", "M17", "st", "yes", "No", "2027-01-01", "2027-01-10 18:00", "1" }, r, err));
	CHECK(r.who == "N0CALL" && r.mode == "M17" && r.modules == "ST" && r.listen == EAccess::yes && r.talk == EAccess::no);
	CHECK(r.from == 1798761600 && r.until == 1799604000);
	CHECK(ParseAccessRow({ "1234567", "", "", "", " ", "", "", "2" }, r, err));	// as if the keys were missing
	CHECK(r.mode == "*" && r.modules == "*" && r.listen == EAccess::yes && r.talk == EAccess::yes && r.from == 0 && r.until == 0);
	CHECK(r.ip.bits == -1);
	CHECK(ParseAccessRow({ "*", "", "", "", "", "", "", "9", "192.0.2.0/24" }, r, err) && r.ip.bits == 120);
	CHECK(!ParseAccessRow({ "*", "", "", "", "", "", "", "9", "192.0.2" }, r, err) && AccessReason(err) == "ip is no address or network");
	CHECK(ParseAccessRow({ "*", "*", "*", "no", "yes", "", "", "3" }, r, err));
	CHECK(r.talk == EAccess::no);
	const SAccessRow bad[] = { { "", "*", "*", "yes", "yes", "", "", "4" }, { "N0CALL; talk=yes", "*", "*", "yes", "no", "", "", "5" },
		{ "N0CALL", "*", "S1", "yes", "yes", "", "", "6" }, { "N0CALL", "*", "*", "1", "yes", "", "", "7" }, { "N0CALL", "*", "*", "yes", "yes", "", "soon", "8" } };
	for (const auto &row : bad)
	{
		err.clear();
		CHECK(!ParseAccessRow(row, r, err) && !err.empty());
	}
	// the reason names no station
	const auto reason = [&](const SAccessRow &row) { ParseAccessRow(row, r, err); return AccessReason(err); };
	CHECK(reason({ "N0 \"CALL", "", "", "", "", "", "", "" }) == "who is no ID, callsign or pattern");
	CHECK(reason({ "N0*CALL", "", "", "", "", "", "", "" }) == "who: '*' only at the end");
	CHECK(reason({ "N0CALL", "", "", "N0CALL", "", "", "", "" }) == "listen: yes, no, ask or login");
	CHECK(reason({ "N0CALL", "", "", "", "", "", "N0CALL", "" }) == "until is no time");
	CHECK(reason({ "", "", "", "", "", "", "", "" }) == "no who");
}

int main()
{
	setenv("TZ", "America/Los_Angeles", 1);	// the result must not depend on it
	tzset();
	WhoOrder();
	PatternAgainstIdAndCall();
	SeveralIds();
	ModeAndModules();
	WhoBeatsMode();
	Tie();
	Time();
	Private();
	Parse();
	Errors();
	ParseTime();
	Row();
	return g_Failures ? 1 : 0;
}
