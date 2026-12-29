// t_service_hub -- logins, queues and handlers of the programs' connections (ServiceHub.h),
// without the listener: what it calls is called here, from this thread

#include <condition_variable>
#include <iostream>
#include <mutex>
#include <sstream>
#include <vector>

#include "Global.h"
#include "Notifier.h"
#include "websocket_lws_notifier.h"
#include "check.h"

SJsonKeys   g_Keys;
CConfigure  g_Configure;
CVersion    g_Version(9, 8, 7);

// the listener's part: only counts
static std::atomic<unsigned> s_Wakes { 0 };
CNotifierManager &CNotifierManager::Instance() { static CNotifierManager i; return i; }
CNotifierManager::CNotifierManager() { m_Running = true; }
CNotifierManager::~CNotifierManager() {}
void CNotifierManager::Wake() { s_Wakes++; }
CWebsocketLwsNotifier::~CWebsocketLwsNotifier() {}

using Hub = CServiceHub;
static const std::string kToken = "0123456789abcdef";

// what the handlers were called with, in their order
static std::mutex s_Mutex;
static std::condition_variable s_Cv;
static std::vector<std::string> s_Calls;
static uint32_t s_Login = 0;		// of the last hello, 0 before
static bool s_Hold = false;		// a handler waits as long as this is set

static void Note(const std::string &what)
{
	std::unique_lock<std::mutex> lock(s_Mutex);
	s_Calls.push_back(what);
	s_Cv.notify_all();
	s_Cv.wait(lock, [] { return !s_Hold; });
}

static void Hold(bool hold)
{
	std::lock_guard<std::mutex> lock(s_Mutex);
	s_Hold = hold;
	s_Cv.notify_all();
}

// waits for n calls, a moment for more than those, and gives them as one text
static std::string Calls(size_t n)
{
	std::unique_lock<std::mutex> lock(s_Mutex);
	s_Cv.wait_for(lock, std::chrono::seconds(5), [&] { return s_Calls.size() >= n; });
	s_Cv.wait_for(lock, std::chrono::milliseconds(50), [&] { return s_Calls.size() > n; });
	std::string s;
	for (const auto &c : s_Calls)
		s += (s.empty() ? "" : " ") + c;
	s_Calls.clear();
	return s;
}

static void Configure(const nlohmann::json &services)
{
	g_Configure.SetData({ { g_Keys.modules.modules, "AS" }, { g_Keys.service.sections, services } });
}

static nlohmann::json Section(const std::string &allow, const std::string &numbers = "")
{
	nlohmann::json s = { { "Token", kToken }, { "Allow", allow } };
	if (!numbers.empty())
		s["Numbers"] = numbers;
	return s;
}

static bool Receive(Hub &hub, const Hub::Conn &conn, const std::string &text, bool binary = false)
{
	return hub.Received(conn, binary, text.data(), text.size(), true);
}

static bool Hello(Hub &hub, const Hub::Conn &conn, const std::string &id, const std::string &token = kToken)
{
	return Receive(hub, conn, nlohmann::json({ { "type", "hello" }, { "service", id }, { "token", token } }).dump());
}

static std::string Next(Hub &hub, const Hub::Conn &conn)
{
	std::string data;
	bool binary = false;
	return hub.Next(conn, data, binary) ? (binary ? "binary" : data) : std::string("closed: ") + Hub::CloseReason(conn);
}

// why a login is refused gets into the log, a token given as the name does not
static void CheckLog(void)
{
	std::ostringstream log;
	auto *const before = std::cerr.rdbuf(log.rdbuf());
	std::cerr.clear();
	const auto said = [&log](const std::string &what) { const bool found = std::string::npos != log.str().find(what); log.str(""); return found; };
	Configure({ { "Status", Section("text", "4712") } });
	{
		Hub hub;
		hub.Start();
		CHECK(!Hello(hub, hub.Opened("192.0.2.21", false), "status") && said("Service login refused from 192.0.2.21: no section [Service.status]\n"));
		CHECK(!Hello(hub, hub.Opened("192.0.2.22", false), kToken, "Status") && !log.str().empty() && !said(kToken));
		CHECK(!Hello(hub, hub.Opened("192.0.2.23", false), "a\nb") && !said("a\nb"));
		CHECK(!Hello(hub, hub.Opened("192.0.2.24", false), "Status", "wrong") && said("Service Status login refused from 192.0.2.24: wrong token\n"));
		CHECK(!Hello(hub, hub.Opened("192.0.2.24", false), "Status") && said("pause"));
		CHECK(!Receive(hub, hub.Opened("192.0.2.25", false), "x") && said("192.0.2.25 closed before a login: no JSON object with a type"));

		const auto a = hub.Opened("192.0.2.26", false);
		CHECK(Hello(hub, a, "Status") && log.str().empty());
		hub.Report(1, "one");
		hub.Report(1, "one");
		hub.Report(2, "nobody");
		CHECK(log.str() == "Service Status: one\n");
		log.str("");
		hub.Send(1, ServiceError(nullptr, "rate"));
		CHECK(said("Service Status: error: rate\n"));
		const auto b = hub.Opened("192.0.2.26", false);
		CHECK(Hello(hub, b, "Status"));
		hub.Report(2, "one");
		CHECK(said("Service Status: one\n"));
		hub.Stop();
	}
	std::cerr.rdbuf(before);
}

int main()
{
	std::cout.setstate(std::ios::failbit);	// the hub's log lines
	CheckLog();
	std::cerr.setstate(std::ios::failbit);
	Hub hub;
	Configure(nlohmann::json::object());
	hub.Start();
	CHECK(!hub.IsEnabled() && !hub.Opened("192.0.2.1", false) && !hub.Find(4711));

	// only one with text or voice is called by its name
	auto voice = Section("voice", "4714"), listen = Section("listen");
	voice["Name"] = "RUND";
	listen["Name"] = "LISTEN";
	listen["Modules"] = "S";
	Configure({ { "voice", voice }, { "listen", listen } });
	hub.Reload();
	CHECK(hub.Find("RUND") && hub.Find("RUND")->id == "voice" && !hub.Find("LISTEN"));

	Configure({ { "status", Section("text", "4711,4712") }, { "gate", Section("access,credentials") } });
	hub.Reload();
	// for a contact list: what takes texts or calls
	const auto numbers = hub.GetNumbers();
	CHECK(numbers.size() == 2 && numbers[1].number == 4712 && numbers[1].name == "status" && !numbers[1].connected);
	hub.SetHandler("hello", [](const SService &s, uint32_t login, const nlohmann::json &m) { s_Login = login; Note(s.id + ":hello" + (m.contains("token") ? "!" : "")); });
	hub.SetHandler("send_text", [&hub](const SService &s, uint32_t, const nlohmann::json &m) { hub.IsConnected(s.id); Note(s.id + ":" + m.at("text").get<std::string>()); });
	hub.SetAudioHandler([](const SService &s, uint32_t, uint32_t call, const int16_t *pcm) { Note(s.id + ":" + std::to_string(call) + "/" + std::to_string(pcm[159])); });
	hub.SetGoneHandler([](const SService &s) { Note(s.id + ":gone"); });
	CHECK(hub.IsEnabled() && hub.Find(4712)->id == "status" && !hub.Find(4713) && !hub.IsConnected("status"));
	CHECK(!hub.Send(0, { { "type", "text" } }) && !hub.Send(1, { { "type", "text" } }));

	// the login
	auto a = hub.Opened("192.0.2.1", false);
	CHECK(Hub::ETodo::nothing == hub.Todo(a));
	CHECK(Hello(hub, a, "status"));
	CHECK(hub.IsConnected("status") && Hub::ETodo::write == hub.Todo(a) && hub.CheckHello(a));
	CHECK(hub.GetNumbers()[0].connected);
	CHECK(Next(hub, a) == "{\"allow\":[\"text\"],\"numbers\":[4711,4712],\"type\":\"welcome\",\"urfd\":\"9.8.7\",\"version\":1}");
	CHECK(Next(hub, a).empty());
	CHECK(hub.GetStatus().dump() == "[{\"allow\":[\"access\",\"credentials\"],\"connected\":false,\"name\":\"gate\"},"
		"{\"allow\":[\"text\"],\"connected\":true,\"name\":\"status\"}]");

	// messages: the handled ones, in their order
	int16_t pcm[kServiceSamples] = {};
	pcm[159] = -5;
	CHECK(Receive(hub, a, "{\"type\":\"send_text\",\"text\":\"one\"}"));
	CHECK(Receive(hub, a, "{\"type\":\"foo\"}"));
	CHECK(Hello(hub, a, "gate"));		// a second hello is nothing
	CHECK(Receive(hub, a, ServiceAudio(7, pcm), true));
	CHECK(Calls(3) == "status:hello status:one status:7/-5");
	CHECK(Receive(hub, a, "{\"type\":\"send_text\",\"ref\":3,\"text\":5}"));
	CHECK(Calls(0).empty());
	CHECK(Next(hub, a) == "{\"reason\":\"send_text: a field of the wrong type\",\"ref\":3,\"type\":\"error\"}");
	CHECK(hub.SendAudio(s_Login, 7, pcm) && Next(hub, a) == "binary");

	const uint32_t status = s_Login;

	// refused: each with its reason
	const auto refused = [&](const std::string &text, bool binary = false) {
		auto c = hub.Opened("192.0.2.9", false);
		CHECK(!Receive(hub, c, text, binary));
		const std::string why = Next(hub, c);
		hub.Closed(c);
		return why;
	};
	CHECK(refused("{\"type\":\"send_text\"}") == "closed: hello comes first");
	CHECK(refused(std::string(324, 'x'), true) == "closed: hello comes first");
	CHECK(refused(std::string(7, 'x'), true) == "closed: binary message of a wrong length");
	CHECK(refused("{\"type\":\"hel") == "closed: no JSON object with a type");
	CHECK(refused(std::string(kServiceTextMax + 1, ' ')) == "closed: message too long");
	CHECK(refused("{\"type\":\"hello\",\"service\":\"nobody\",\"token\":\"\"}") == "closed: login refused");
	CHECK(refused("{\"type\":\"hello\",\"service\":\"status\",\"token\":5}") == "closed: login refused");
	CHECK(refused("{\"type\":\"hello\",\"service\":\"status\",\"token\":\"" + kToken + "\"}") == "closed: too many attempts, try again later");
	CHECK(hub.IsConnected("status"));
	auto late = hub.Opened("192.0.2.2", false);
	CHECK(!hub.CheckHello(late) && Next(hub, late) == "closed: no hello");
	hub.Closed(late);

	// credentials: from this host only, and the pause of one service is not the other's
	auto g = hub.Opened("192.0.2.9", false);
	CHECK(!Hello(hub, g, "gate") && Next(hub, g).find("closed: credentials need") == 0);
	hub.Closed(g);
	g = hub.Opened("192.0.2.9", true);
	CHECK(Hello(hub, g, "gate"));
	CHECK(Calls(1) == "gate:hello");

	// a second login takes the place of the first, what the first one sent counts,
	// and what is for the first one, an error of it too, never goes to the second
	const uint32_t gate = s_Login;
	Hold(true);
	CHECK(Receive(hub, a, "{\"type\":\"send_text\",\"text\":\"two\"}"));
	CHECK(Receive(hub, a, "{\"type\":\"send_text\",\"text\":3}"));
	CHECK(Receive(hub, a, "{\"type\":\"send_text\",\"text\":\"three\"}"));
	auto b = hub.Opened("192.0.2.3", false);
	CHECK(Hello(hub, b, "status"));		// although a handler waits
	CHECK(hub.IsConnected("status") && Hub::ETodo::close == hub.Todo(a) && Next(hub, a) == "closed: replaced by another login");
	CHECK(!Receive(hub, a, "{\"type\":\"send_text\",\"text\":\"four\"}"));
	CHECK(!hub.Send(status, { { "type", "text" } }));	// no handler knows of the end yet
	hub.Closed(a);
	Hold(false);
	CHECK(Calls(4) == "status:two status:three status:gone status:hello");
	CHECK(s_Login != status && !hub.Send(status, { { "type", "text" } }) && !hub.SendAudio(status, 7, pcm));
	CHECK(hub.Send(gate, { { "type", "text" } }));
	CHECK(Next(hub, b).find("\"type\":\"welcome\"") != std::string::npos && Next(hub, b).empty());

	// one that does not read: 512 messages wait
	unsigned sent = 0;
	while (hub.Send(s_Login, { { "type", "text" } }) && sent < 1000)
		sent++;
	CHECK(512 == sent && !hub.IsConnected("status") && hub.IsConnected("gate"));
	CHECK(Hub::ETodo::close == hub.Todo(b) && Next(hub, b) == "closed: too slow");
	CHECK(Calls(1) == "status:gone");
	hub.Closed(b);

	// one that sends more than is handled
	b = hub.Opened("192.0.2.3", false);
	CHECK(Hello(hub, b, "status"));
	CHECK(Calls(1) == "status:hello");
	Hold(true);
	CHECK(Receive(hub, b, "{\"type\":\"send_text\",\"text\":\"x\"}"));
	CHECK(Calls(1) == "status:x");		// waits in the handler
	sent = 0;
	while (Receive(hub, b, "{\"type\":\"foo\"}") && sent < 1000)
		sent++;
	CHECK(512 == sent && Next(hub, b) == "closed: too fast");
	hub.Closed(b);
	Hold(false);
	CHECK(Calls(1) == "status:gone");

	// a reload: the changed one goes with what it sent, the other stays
	b = hub.Opened("192.0.2.3", false);
	CHECK(Hello(hub, b, "status"));
	CHECK(Calls(1) == "status:hello");
	Hold(true);
	CHECK(Receive(hub, b, "{\"type\":\"send_text\",\"text\":\"y\"}"));
	CHECK(Calls(1) == "status:y");
	CHECK(Receive(hub, b, "{\"type\":\"send_text\",\"text\":\"z\"}"));
	Configure({ { "status", Section("text", "4713") }, { "gate", Section("access,credentials") } });
	const unsigned wakes = s_Wakes;
	hub.Reload();
	CHECK(s_Wakes > wakes && hub.IsConnected("gate") && !hub.IsConnected("status") && hub.Find(4713) && !hub.Find(4711));
	CHECK(Hub::ETodo::close == hub.Todo(b) && Hub::ETodo::nothing != hub.Todo(g) && Next(hub, b) == "closed: the service was changed");
	hub.Closed(b);
	Hold(false);
	CHECK(Calls(1) == "status:gone");
	hub.Closed(g);
	CHECK(Calls(1) == "gate:gone");

	// not more connections than there may be
	std::vector<Hub::Conn> many;
	while (auto c = hub.Opened("192.0.2.3", false))
		many.push_back(c);
	CHECK(18 == many.size());
	for (const auto &c : many)
		hub.Closed(c);
	CHECK(nullptr != hub.Opened("192.0.2.3", false));

	Configure(nlohmann::json::object());
	hub.Reload();
	CHECK(!hub.IsEnabled() && hub.GetStatus().empty());
	hub.Stop();
	return g_Failures;
}
