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
	CHECK("N0CALL|*|*" == Who(rules, 1234567, "N0CALL"));	// both whole: the earlier rule
	CHECK("N0CALL|*|*" == Who(rules, 0, "N0CALL"));
	CHECK("N0CALL|*|*" == Who(rules, 7654321, "N0CALL-7"));
	CHECK("N0C*|*|*" == Who(rules, 0, "N0CXX"));
	CHECK("N0*|*|*" == Who(rules, 0, "N0ABC"));
	CHECK("1234*|*|*" == Who(rules, 1234999, ""));
	CHECK("*|*|*" == Who(rules, 99, "DL1ABC"));
	CHECK("*|*|*" == Who(rules, 0, ""));
	CHECK("N0CALL|*|*" == Who(rules, 0, "n0call/p"));
	CHECK("N0CALL|*|*" == Who(rules, 0, "N0CALL.1"));
	CHECK("N0CALL|*|*" == Who(rules, 0, "N0CALL  "));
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

static void ModeAndModules()
{
	CAccessRules rules;
	rules.Add(Rule("N0CALL"));
	rules.Add(Rule("N0CALL; modules=ST"));
	rules.Add(Rule("N0CALL; mode=M17"));
	rules.Add(Rule("N0CALL; mode=DMR; modules=S"));
	rules.Add(Rule("N0CALL; mode=DMR; modules=A"));
	CHECK("N0CALL|*|ST" == Who(rules, 0, "N0CALL", "YSF", 'S'));
	CHECK("N0CALL|*|*" == Who(rules, 0, "N0CALL", "YSF", 'B'));
	CHECK("N0CALL|*|ST" == Who(rules, 0, "N0CALL", "YSF", 'T'));	// modules over *, when no mode is named
	CHECK("N0CALL|M17|*" == Who(rules, 0, "N0CALL", "M17", 'T'));	// a mode over modules
	CHECK("N0CALL|M17|*" == Who(rules, 0, "N0CALL", "m17", 'S'));
	CHECK("N0CALL|DMR|S" == Who(rules, 0, "N0CALL", "DMR", 'S'));
	CHECK("N0CALL|DMR|A" == Who(rules, 0, "N0CALL", "dmr", 'a'));
	CHECK("N0CALL|*|*" == Who(rules, 0, "N0CALL", "DMR", 'B'));
}

static void WhoBeatsMode()
{
	CAccessRules rules;
	rules.Add(Rule("*; mode=M17; modules=S"));
	rules.Add(Rule("N0CALL"));
	CHECK("N0CALL|*|*" == Who(rules, 0, "N0CALL", "M17", 'S'));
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
	CHECK("N0CALL|*|*" == Who(rules, 0, "N0CALL", "M17", 'S', 1200));
	CHECK("N0CALL|*|*" == Who(rules, 0, "N0CALL", "M17", 'S', 2399));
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

int main()
{
	setenv("TZ", "America/Los_Angeles", 1);	// the result must not depend on it
	tzset();
	WhoOrder();
	PatternAgainstIdAndCall();
	ModeAndModules();
	WhoBeatsMode();
	Tie();
	Time();
	Private();
	Parse();
	Errors();
	ParseTime();
	return g_Failures ? 1 : 0;
}
