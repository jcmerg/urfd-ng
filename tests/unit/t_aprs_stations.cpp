// t_aprs_stations -- the settings of [APRS]' stations, their commands and aprs.dat, and what a
// radio is asked for (AprsStations.h)

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include "AprsStations.h"
#include "check.h"

using EBy = CAprsStations::EBy;
using ESend = CAprsRadio::ESend;

static constexpr uint32_t ID = 1234567;

static SAprsSettings On(bool on)
{
	SAprsSettings s;
	s.on = on;
	return s;
}
static SAprsSettings Every(unsigned interval)
{
	SAprsSettings s;
	s.interval = interval;
	return s;
}
static std::string Say(CAprsStations &s, const std::string &text, uint32_t id = ID)
{
	return s.Command(id, text, "N0CALL-10", "URF001").value_or("(no command)");
}
static std::string Content(const std::string &path)
{
	std::ifstream f(path);
	std::ostringstream s;
	s << f.rdbuf();
	return s.str();
}

static void Lines()
{
	uint32_t id = 0;
	SAprsSettings s;
	std::string error;
	CHECK(ParseAprsId("1234567; interval=600; ssid=9; text=On the road", id, s, error));
	CHECK(ID == id && !s.on && 600 == s.interval && 9 == s.ssid && "On the road" == s.text.value_or(""));
	CHECK(ParseAprsId("1234568;OFF", id, s, error) && 1234568 == id && false == s.on && !s.interval);
	for (const char *bad : { "", "N0CALL; off", "0; on", "1234567; perhaps", "1234567; interval=59", "1234567; interval=3601", "1234567; ssid=16",
		"1234567; interval=", "1234567; text=a|b", "1234567; text=1234567890123456789012345678", "1234567; off=1" })
	{
		error.clear();
		CHECK(!ParseAprsId(bad, id, s, error) && !error.empty());
	}
}

static void Commands()
{
	CAprsStations s;
	CHECK("APRS on, every 5 min, N0CALL-10, via URF001" == Say(s, "APRS"));
	CHECK("APRS on, every 10 min, N0CALL-10, via URF001" == Say(s, " aprs int 10 \r\n"));
	CHECK("APRS on, every 10 min, N0CALL-7, via URF001" == Say(s, "Aprs Ssid 7"));
	CHECK("APRS on, every 10 min, N0CALL, via URF001" == Say(s, "APRS SSID 0"));
	CHECK("APRS on, every 10 min, N0CALL, On the  Road" == Say(s, "APRS TXT On the  Road"));
	CHECK("APRS off" == Say(s, "APRS OFF") && !s.Get(ID).on);
	CHECK("APRS off" == Say(s, "aprs"));
	CHECK("APRS on, every 10 min, N0CALL, On the  Road" == Say(s, "aprs on"));
	CHECK("APRS on, every 10 min, N0CALL, via URF001" == Say(s, "APRS TXT"));
	CHECK(s.Get(ID).text.empty() && s.Get(ID + 1).ssid == std::nullopt);

	for (const char *t : { "APRS INT", "APRS INT 0", "APRS INT 61", "APRS INT five", "APRS INT 5 6" })
		CHECK(0 == Say(s, t).find("APRS INT: 1"));
	for (const char *t : { "APRS SSID", "APRS SSID 16", "APRS SSID -1" })
		CHECK(0 == Say(s, t).find("APRS SSID: 0"));
	for (const char *t : { "APRS TXT a~b", "APRS TXT Gr\xC3\xBC\xC3\x9F" "e", "APRS TXT 1234567890123456789012345678" })
		CHECK(0 == Say(s, t).find("APRS TXT: up"));
	{
		// what the station set goes, what the page set stays; a second time and for one without settings: nothing
		CAprsStations r;
		SAprsSettings page;
		page.ssid = 9;
		CHECK(r.SetAdmin(ID, page).empty());
		CHECK("APRS off" == (Say(r, "APRS SSID 7"), Say(r, "APRS OFF")));
		CHECK("APRS on, every 5 min, N0CALL-9, via URF001" == Say(r, "aprs reset"));
		CHECK("APRS on, every 5 min, N0CALL-9, via URF001" == Say(r, "APRS RESET") && CAprsStations::Help() == Say(r, "APRS RESET now"));
		CHECK(r.SetAdmin(ID, SAprsSettings()).empty() && r.List()["stations"].empty());
		CHECK("APRS on, every 5 min, N0CALL-10, via URF001" == Say(r, "APRS RESET"));

		// the page after the station: its values go, its off stays
		Say(r, "APRS SSID 7");
		Say(r, "APRS INT 10");
		CHECK(r.SetAdmin(ID, page).empty() && 9u == r.Get(ID).ssid && 300 == r.Get(ID).interval);
		Say(r, "APRS SSID 5");
		CHECK(5u == r.Get(ID).ssid);
		Say(r, "APRS OFF");
		page.on = true;
		CHECK(r.SetAdmin(ID, page).empty() && !r.Get(ID).on && 9u == r.Get(ID).ssid);
		CHECK(r.SetAdmin(ID, SAprsSettings()).empty() && !r.Get(ID).on && !r.Get(ID).ssid);
	}
	CHECK(CAprsStations::Help() == Say(s, "APRS help") && CAprsStations::Help() == Say(s, "APRS ON now"));
	CHECK(600 == s.Get(ID).interval);
	for (const char *t : { "", " ", "Hello", "APRSON", "my APRS", "SMS N0CALL hello" })
		CHECK("(no command)" == Say(s, t));

	// a callsign APRS cannot have; off holds all the same
	CHECK("Your callsign does not fit APRS, nothing goes there" == s.Command(ID + 2, "APRS", "", "URF001"));
	CHECK("APRS off" == s.Command(ID + 2, "APRS OFF", "", "URF001") && !s.Get(ID + 2).on);
}

static void Precedence()
{
	CAprsStations s;
	bool unknown = true;
	SAprsSettings ini = Every(600);
	ini.ssid = 9;
	s.SetIni(Every(120), { { ID, ini }, { ID + 1, On(false) } });
	CHECK(s.Get(ID).on && EBy::standard == s.Get(ID).onBy && 600 == s.Get(ID).interval && EBy::ini == s.Get(ID).intervalBy && 9 == s.Get(ID).ssid);
	CHECK(120 == s.Get(ID + 2).interval && EBy::standard == s.Get(ID + 2).intervalBy);
	CHECK(std::vector<uint32_t>{ ID + 1 } == s.Off(unknown) && !unknown);

	CHECK(s.SetAdmin(ID, Every(900)).empty() && 900 == s.Get(ID).interval && EBy::admin == s.Get(ID).intervalBy && 9 == s.Get(ID).ssid);
	Say(s, "APRS INT 2");
	CHECK(120 == s.Get(ID).interval && EBy::station == s.Get(ID).intervalBy);
	CHECK(s.SetAdmin(ID, {}).empty() && 600 == s.Get(ID).interval && EBy::ini == s.Get(ID).intervalBy);

	// nobody lifts the station's own
	Say(s, "APRS OFF");
	s.SetAdmin(ID, On(true));
	s.SetDefault(On(true));
	s.SetIni(On(true), { { ID, On(true) } });
	CHECK(!s.Get(ID).on && EBy::station == s.Get(ID).onBy);
	CHECK(std::vector<uint32_t>{ ID } == s.Off(unknown));

	// the default: the admin page's before urfd.ini's; whom only it has off is not in the list
	s.SetDefault(On(false));
	CHECK(!s.Get(ID + 5).on && EBy::standard == s.Get(ID + 5).onBy && 300 == s.Get(ID + 5).interval);
	CHECK(std::vector<uint32_t>{ ID } == s.Off(unknown));
	Say(s, "APRS ON", ID + 5);
	CHECK(s.Get(ID + 5).on);
	s.SetDefault({});
	CHECK(s.Get(ID + 6).on);

	const auto j = s.List();
	CHECK(true == j["default"]["on"] && "ini" == j["default"]["on_by"] && 2 == j["stations"].size());
	CHECK(ID == j["stations"][0]["dmrid"] && false == j["stations"][0]["on"] && "station" == j["stations"][0]["on_by"] && true == j["stations"][0]["admin"]);
	CHECK(j["stations"][0]["ssid"].is_null() && false == j["stations"][1]["admin"]);
}

static void File()
{
	char dir[] = "/tmp/t_aprs_XXXXXX";
	if (!mkdtemp(dir))
	{
		CHECK(!"mkdtemp");
		return;
	}
	const std::string path = std::string(dir) + "/aprs.dat";
	{
		CAprsStations s;
		CHECK(s.Load(path).empty() && s.Save().empty() && access(path.c_str(), F_OK));	// nothing was set: no file
		Say(s, "APRS OFF");
		Say(s, "APRS TXT On the road");
		SAprsSettings admin = Every(900);
		admin.ssid = 0;
		s.SetAdmin(ID + 1, admin);
		s.SetDefault(Every(60));
		CHECK(s.Save().empty());
	}
	const auto kept = nlohmann::json::parse(Content(path));
	CHECK(kept == nlohmann::json::parse(R"({"default":{"interval":60},"stations":{"1234567":{"station":{"on":false,"text":"On the road"}},"1234568":{"admin":{"interval":900,"ssid":0}}}})"));
	{
		CAprsStations s;
		bool unknown = false;
		CHECK(s.Load(path).empty() && s.IsReadable());
		CHECK(!s.Get(ID).on && EBy::station == s.Get(ID).onBy && "On the road" == s.Get(ID).text && 60 == s.Get(ID).interval);
		CHECK(900 == s.Get(ID + 1).interval && 0 == s.Get(ID + 1).ssid);

		// a damaged one: nobody is sent, and it is left as it is
		for (const char *bad : { "{\"default\":{},\"stat", "{}", "{\"default\":{},\"stations\":{\"x\":{}}}", "{\"default\":{\"interval\":5},\"stations\":{}}", "{\"default\":{\"on\":1},\"stations\":{}}" })
		{
			std::ofstream(path) << bad;
			CHECK(!s.Load(path).empty() && !s.IsReadable());
			CHECK(!s.Get(ID + 9).on && s.Off(unknown).empty() && unknown);
			CHECK("Not changed, please ask the operator" == Say(s, "APRS ON") && !s.SetAdmin(ID, On(true)).empty() && !s.SetDefault(On(true)).empty());
			CHECK(s.Save().empty() && bad == Content(path));
		}
		unlink(path.c_str());
		CHECK(s.Load(path).empty() && s.Get(ID + 9).on);
	}
	rmdir(dir);
	{
		// it cannot be written: the setting holds, each try has the error
		CAprsStations s;
		CHECK(s.Load(path).empty());
		Say(s, "APRS OFF");
		CHECK(!s.Save().empty() && !s.Save().empty() && !s.Get(ID).on);
		// until it can be written
		CHECK(0 == mkdir(dir, 0700) && s.Save().empty());
		CAprsStations again;
		CHECK(again.Load(path).empty() && !again.Get(ID).on);
		unlink(path.c_str());
		CHECK(s.Save().empty() && access(path.c_str(), F_OK));	// nothing new
		rmdir(dir);
	}
}

struct SRadio
{
	CAprsRadio x;
	int now = 0;	// seconds
	bool on = true;
	unsigned interval = 300;

	DmrClock::time_point Time() const { return DmrClock::time_point(std::chrono::hours(1000)) + std::chrono::seconds(now); }
	// the first that comes within some seconds
	ESend Next(int within = 5)
	{
		for (const int end = now + within; now <= end; now++)
			if (const auto s = x.Next(on, interval, Time()); ESend::nothing != s)
				return s;
		return ESend::nothing;
	}
	bool Confirms(ESend s)
	{
		const bool good = s == Next();
		x.Ended(EDmrEnd::confirmed, Time());
		return good;
	}
};

static void Radio()
{
	SRadio r;
	CHECK(ESend::nothing == r.Next());
	r.x.Registered(r.Time());
	CHECK(ESend::registered == r.Next(0));
	CHECK(ESend::nothing == r.Next());	// one after the other
	r.x.Registered(r.Time());	// the radio says it once more
	r.x.Ended(EDmrEnd::confirmed, r.Time());
	r.x.Registered(r.Time());
	CHECK(r.Confirms(ESend::start) && ESend::nothing == r.Next(1000));
	r.x.Reported();
	CHECK(ESend::nothing == r.Next());

	// another interval, off, on; off and it goes on reporting
	r.interval = 600;
	CHECK(r.Confirms(ESend::stop) && r.Confirms(ESend::start) && ESend::nothing == r.Next());
	r.on = false;
	CHECK(r.Confirms(ESend::stop) && ESend::nothing == r.Next());
	r.x.Reported();
	CHECK(r.Confirms(ESend::stop) && ESend::nothing == r.Next());
	r.on = true;
	CHECK(r.Confirms(ESend::start) && ESend::nothing == r.Next());

	// it registers again: anew. It refuses, as it still reports: stop and once more, then no more
	r.now += 100;
	r.x.Registered(r.Time());
	CHECK(r.Confirms(ESend::registered) && r.Confirms(ESend::start));
	CHECK(r.x.Refused() && r.x.Refused());
	CHECK(r.Confirms(ESend::stop) && r.Confirms(ESend::start));
	CHECK(!r.x.Refused() && ESend::nothing == r.Next(1000));
	r.x.Registered(r.Time());
	CHECK(r.Confirms(ESend::registered) && r.Confirms(ESend::start));

	// not there: quiet until it is heard; its registration may come at once
	r.interval = 60;
	CHECK(ESend::stop == r.Next());
	r.x.Ended(EDmrEnd::unconfirmed, r.Time());
	CHECK(ESend::nothing == r.Next(1000));
	r.x.Reported();
	CHECK(r.Confirms(ESend::stop) && ESend::start == r.Next());
	r.x.Busy(r.Time());
	CHECK(ESend::nothing == r.Next(25) && r.Confirms(ESend::start));
	r.x.SwitchedOff();
	r.interval = 120;
	CHECK(ESend::nothing == r.Next(1000));

	// switched off by its owner: it gets its answer and nothing else
	r.on = false;
	r.x.Registered(r.Time());
	CHECK(r.Confirms(ESend::registered) && ESend::nothing == r.Next());

	// urfd was restarted: a radio that reports as urfd asked it to is asked anew
	SRadio known;
	known.x.Reported();
	CHECK(known.Confirms(ESend::stop) && known.Confirms(ESend::start) && ESend::nothing == known.Next());

	// heard by another hotspot: what the first one asked it for still holds
	SRadio other;
	other.x = CAprsRadio(known.x.Interval());
	other.x.Reported();
	CHECK(300 == known.x.Interval() && ESend::nothing == other.Next(1000));
	other.interval = 600;
	CHECK(other.Confirms(ESend::stop) && other.Confirms(ESend::start));
}

int main()
{
	Lines();
	Commands();
	Precedence();
	File();
	Radio();
	std::printf("t_aprs_stations %s\n", g_Failures ? "FAILED" : "ok");
	return g_Failures ? 1 : 0;
}
