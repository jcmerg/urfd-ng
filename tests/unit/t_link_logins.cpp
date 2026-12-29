// t_link_logins -- which callsign has logged in from which address (LinkLogins.h)

#include <cstdio>
#include <fstream>

#include "LinkLogins.h"
#include "check.h"

int main()
{
	using L = CLinkLogins;
	CHECK(L::Place("192.0.2.7") == "192.0.2.7");
	CHECK(L::Place("::ffff:192.0.2.7") == "192.0.2.7");
	CHECK(L::Place("2001:db8:1:2:3:4:5:6") == "2001:db8:1:2::/64");
	CHECK(L::Place("0.0.0.0").empty() && L::Place("::").empty() && L::Place("::1").empty() && L::Place("").empty() && L::Place("x").empty());

	// a login counts for its callsign and connection, and for a while after it
	L l;
	const std::time_t t = 1000000;
	CHECK(l.Seen("N0CALL", "192.0.2.7", t));
	CHECK(!l.Seen("N0CALL", "192.0.2.7", t));
	CHECK(l.Has("N0CALL", "192.0.2.7", t) && l.Has("N0CALL", "192.0.2.7", t + L::kGrace - 1));
	CHECK(!l.Has("N0CALL", "192.0.2.7", t + L::kGrace));
	CHECK(!l.Has("N1CALL", "192.0.2.7", t) && !l.Has("N0CALL", "192.0.2.8", t) && !l.Has("", "", t));
	l.Seen("N0CALL", "2001:db8:1:2::5", t);
	CHECK(l.Has("N0CALL", "2001:db8:1:2::9", t) && !l.Has("N0CALL", "2001:db8:1:3::5", t));
	l.Seen("N0CALL", "0.0.0.0", t);
	CHECK(!l.Has("N0CALL", "0.0.0.0", t));
	CHECK(!l.Tick(t + 1) && l.Tick(t + L::kGrace) && !l.Tick(t + L::kGrace));

	// the page's are kept in the file, those that are over are not
	const std::string path = "t_link_logins.tmp";
	std::remove(path.c_str());
	CHECK(l.Load(path, t).empty());
	CHECK(l.Allow("N0CALL", "192.0.2.7", t + 100) && l.Allow("N1CALL", "2001:db8::1", t + 50) && !l.Allow("N0CALL", "", t + 100));
	CHECK(l.AllowedUntil("N0CALL", "192.0.2.7", t) == t + 100 && !l.AllowedUntil("N0CALL", "192.0.2.7", t + 100));
	CHECK(l.Save().empty());
	L again;
	CHECK(again.Load(path, t + 60).empty());
	CHECK(again.Has("N0CALL", "192.0.2.7", t + 60) && !again.Has("N1CALL", "2001:db8::1", t + 40));
	CHECK(again.Take("N0CALL", "192.0.2.7") && !again.Take("N0CALL", "192.0.2.7") && !again.Has("N0CALL", "192.0.2.7", t + 60));
	CHECK(again.Save().empty());
	CHECK(l.Load(path, t).empty() && !l.Has("N0CALL", "192.0.2.7", t));
	{ std::ofstream f(path); f << "{"; }
	CHECK(!l.Load(path, t).empty() && !l.Has("N0CALL", "192.0.2.7", t));
	std::remove(path.c_str());
	return g_Failures;
}
