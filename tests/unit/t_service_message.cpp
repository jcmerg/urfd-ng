// t_service_message -- a service's section and its messages (ServiceMessage.h)

#include "ServiceMessage.h"
#include "check.h"

static const ServiceKeys kText = { { "Token", "0123456789abcdef" }, { "Allow", "text" }, { "Numbers", "4711, 4712,4711" } };

// the remarks as one text; keys: added to kText, an empty value takes the key away
static std::string Remarks(const ServiceKeys &keys, SService *out = nullptr)
{
	ServiceKeys all = kText;
	for (const auto &[k, v] : keys)
	{
		if (v.empty())
			all.erase(k);
		else
			all[k] = v;
	}
	SService service;
	ServiceRemarks errors, warnings;
	const bool ok = ParseService("status", all, "AS", service, errors, warnings);
	CHECK(ok == errors.empty());
	std::string s;
	for (const auto &e : errors)
		s += "E " + e.second + "\n";
	for (const auto &w : warnings)
		s += "W " + w.second + "\n";
	CHECK(s.find("0123456789") == std::string::npos);
	if (out)
		*out = service;
	return s;
}

static bool Has(const std::string &s, const char *part)
{
	return s.find(part) != std::string::npos;
}

static void Section()
{
	SService s;
	CHECK(Remarks({}, &s).empty());
	CHECK(s.id == "status" && s.text && !s.voice && !s.links && s.rate == 30 && s.calls == 2);
	CHECK((s.numbers == std::vector<uint32_t>{ 4711, 4712 }));
	CHECK((s.Allow() == std::vector<std::string>{ "text" }));

	CHECK(Remarks({ { "Allow", "Voice, announce listen" }, { "Name", "Rund" }, { "Callsign", "n0call" }, { "Modules", "s,A" },
		{ "Links", "true" }, { "Rate", "5" }, { "Calls", "26" } }, &s).empty());
	CHECK(s.voice && s.announce && s.listen && !s.text && s.links && s.rate == 5 && s.calls == 26);
	CHECK(s.name == "RUND" && s.callsign == "N0CALL" && s.modules == "SA");
	CHECK(Remarks({ { "Allow", "position,access,credentials" }, { "Numbers", "" } }, &s).empty());
	CHECK((s.Allow() == std::vector<std::string>{ "position", "access", "credentials" }));

	CHECK(Has(Remarks({ { "Token", "0123456789abcde" } }), "E Token: at least 16"));
	CHECK(Has(Remarks({ { "Token", "" } }), "E Token: at least 16"));
	CHECK(Has(Remarks({ { "Allow", "" } }), "E Allow: text, voice"));
	CHECK(Has(Remarks({ { "Allow", "text,sms" } }), "E Allow: unknown right sms"));
	for (const char *n : { "0", "16777216", "abc", "4711x", "123456789" })
		CHECK(Has(Remarks({ { "Numbers", n } }), "is no DMR ID"));
	for (const char *n : { "4000", "4026", "9990" })
		CHECK(Has(Remarks({ { "Numbers", n } }), "has a meaning of its own"));
	CHECK(Remarks({ { "Numbers", "3999,4027,9991,16777215" } }).empty());
	CHECK(Has(Remarks({ { "Numbers", "" } }), "E text and voice need Numbers"));
	CHECK(Has(Remarks({ { "Rate", "0" } }), "E Rate: a number from 1 to 6000"));
	CHECK(Has(Remarks({ { "Calls", "27" } }), "E Calls: a number from 1 to 26"));
	CHECK(Has(Remarks({ { "Allow", "listen" }, { "Numbers", "" } }), "E announce and listen need Modules"));
	CHECK(Has(Remarks({ { "Allow", "listen" }, { "Numbers", "" }, { "Modules", "B" } }), "E Modules: B is no configured module"));
	CHECK(Has(Remarks({ { "Allow", "announce" }, { "Numbers", "" }, { "Modules", "S" } }), "E announce needs Callsign"));
	CHECK(Has(Remarks({ { "Allow", "announce" }, { "Numbers", "" }, { "Modules", "S" }, { "Callsign", "RUND" } }), "E Callsign: RUND"));
	CHECK(Has(Remarks({ { "Allow", "listen" }, { "Numbers", "" }, { "Modules", "S" } }), "E listen needs Callsign or Name"));
	CHECK(Remarks({ { "Allow", "listen" }, { "Numbers", "" }, { "Modules", "S" }, { "Name", "RUND" } }).empty());
	CHECK(Has(Remarks({ { "Allow", "access" } }, &s), "W Numbers does nothing"));
	CHECK(s.numbers.empty());
	CHECK(Has(Remarks({ { "Modules", "S" }, { "Callsign", "N0CALL" } }), "W Modules does nothing"));
}

static void Names()
{
	for (const char *n : { "STATUS", "RUND", "A", "1234AB" })
		CHECK(Remarks({ { "Name", n } }).empty());
	for (const char *n : { "ALL", "echo", "PARROT", "N0CALL", "GATE1", "M17", "URFABC", "XRFABCD", "TOOLONGX", "A-B", "1234" })
		CHECK(Has(Remarks({ { "Name", n } }), "E Name: "));
	CHECK(IsServiceId("my-gate_2") && !IsServiceId("") && !IsServiceId("a b") && !IsServiceId("a.b"));
	CHECK(IsServiceKey("Token") && !IsServiceKey("token") && !IsServiceKey("Foo"));
}

static void Text()
{
	nlohmann::json m;
	CHECK(ParseServiceText("{\"type\":\"hello\",\"foo\":[1]}", m) && m["type"] == "hello");
	for (const char *t : { "", "{\"type\":\"hel", "[]", "{}", "{\"type\":5}", "null", "\"type\"", "{\"type\":\"a\"} x" })
		CHECK(!ParseServiceText(t, m));
	CHECK(ServiceText({ { "type", "text" }, { "text", "a\xff" "b" } }) == "{\"text\":\"a\xef\xbf\xbd" "b\",\"type\":\"text\"}");
}

static void Audio()
{
	int16_t in[kServiceSamples], out[kServiceSamples];
	for (size_t i = 0; i < kServiceSamples; i++)
		in[i] = int16_t(i * 411 - 32768);
	const std::string d = ServiceAudio(0x81020304, in);
	CHECK(d.size() == 324 && d.substr(0, 6) == std::string("\x04\x03\x02\x81\x00\x80", 6));
	uint32_t call = 0;
	CHECK(ParseServiceAudio(d, call, out) && call == 0x81020304);
	CHECK(std::equal(in, in + kServiceSamples, out));
	CHECK(!ParseServiceAudio(d.substr(0, 7), call, out));
	CHECK(!ParseServiceAudio("", call, out));
	CHECK(!ParseServiceAudio(d + "x", call, out));
}

static void Input()
{
	using E = CServiceInput::EState;
	CServiceInput in;
	CHECK(E::more == in.Add(false, "ab", 2, false));
	CHECK(E::whole == in.Add(false, "c", 1, true));
	CHECK(in.Take() == "abc" && in.Take().empty());
	const std::string big(kServiceTextMax, 'x');
	CHECK(E::whole == in.Add(false, big.data(), big.size(), true));
	in.Take();
	CHECK(E::more == in.Add(false, big.data(), big.size(), false));
	CHECK(E::toolong == in.Add(false, "x", 1, true));
	CHECK(E::whole == in.Add(true, big.data(), 324, true));
	in.Take();
	CHECK(E::toolong == in.Add(true, big.data(), 325, true));
}

// "from>to:text", or what is wrong
static std::string SendText(const char *text)
{
	SService service;
	service.numbers = { 4711, 4712 };
	service.name = "STATUS";
	nlohmann::json message;
	CHECK(ParseServiceText(text, message));
	SServiceText t;
	const std::string wrong = ParseSendText(message, service, t);
	const auto name = [](const SStationId &id) { return id.dmrid ? std::to_string(id.dmrid) : id.callsign; };
	return wrong.empty() ? name(t.from) + ">" + name(t.to) + ":" + t.text : wrong;
}

static void Texts()
{
	CHECK(SendText(R"({"type":"send_text","from":4712,"to":1234567,"text":"a"})") == "4712>1234567:a");
	CHECK(SendText(R"({"type":"send_text","from":"4711","to":"1234567","text":"a"})") == "4711>1234567:a");
	CHECK(SendText(R"({"type":"send_text","from":"Status","to":"n0call-p","text":" "})") == "STATUS>N0CALL-P: ");
	for (const char *from : { "4713", "\"OTHER\"", "\"\"", "0" })
		CHECK(SendText((std::string(R"({"type":"send_text","to":1234567,"text":"a","from":)") + from + "}").c_str()).substr(0, 5) == "from:");
	CHECK(SendText(R"({"type":"send_text","to":1234567,"text":"a"})").substr(0, 5) == "from:");
	for (const char *to : { "0", "16777216", "\"\"", "\"@ALL\"", "\"N0CALL S\"", "\"N0CALLXY\"", "\"N0CALL-PPP\"" })
		CHECK(SendText((std::string(R"({"type":"send_text","from":4711,"text":"a","to":)") + to + "}").c_str()).substr(0, 3) == "to:");
	CHECK(SendText(R"({"type":"send_text","from":4711,"to":1234567})").substr(0, 5) == "text:");
	CHECK(SendText(R"({"type":"send_text","from":4711,"to":1234567,"text":""})").substr(0, 5) == "text:");
	for (const char *bad : { R"({"type":"send_text","from":[4711],"to":1234567,"text":"a"})", R"({"type":"send_text","from":4711,"to":-1,"text":"a"})",
			R"({"type":"send_text","from":4711,"to":1234567,"text":5})" })
	{
		bool thrown = false;
		try { SendText(bad); } catch (const nlohmann::json::exception &) { thrown = true; }
		CHECK(thrown);
	}
}

static void Rate()
{
	using namespace std::chrono;
	CServiceRate rate;
	const auto t0 = steady_clock::now();
	for (int i = 0; i < 3; i++)
		CHECK(rate.Take(3, t0 + seconds(10 * i)));
	// what is refused does not count
	CHECK(!rate.Take(3, t0 + seconds(30)) && !rate.Take(3, t0 + seconds(59)));
	CHECK(rate.Take(3, t0 + seconds(60)) && !rate.Take(3, t0 + seconds(61)));
	CHECK(rate.Take(3, t0 + seconds(70)));
}

int main()
{
	Section();
	Names();
	Text();
	Audio();
	Input();
	Texts();
	Rate();
	return g_Failures;
}
