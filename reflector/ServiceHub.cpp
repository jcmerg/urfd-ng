// ServiceHub -- the operator's own programs and their connections
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <algorithm>
#include <iostream>
#include <sstream>

#include "Global.h"
#include "Notifier.h"
#include "RejectLog.h"
#include "ThreadName.h"

static constexpr size_t kQueue = 512;		// messages of a connection waiting, each way
static constexpr unsigned kWaiting = 16;	// connections more than there are services
static constexpr std::chrono::hours kReportAgain { 1 };

// the codes of a closing frame (RFC 6455)
enum : uint16_t { WS_AWAY = 1001, WS_BROKEN = 1007, WS_POLICY = 1008, WS_TOOLONG = 1009 };

struct CServiceHub::SConn
{
	SConn(const std::string &a, bool l) : addr(a), local(l) {}

	const std::string addr;
	const bool local;
	CServiceInput input;		// the listener's thread only
	// the rest under m_Mutex
	std::shared_ptr<const SService> service;	// since its login
	uint32_t login = 0;			// its number, set with service
	std::deque<std::pair<bool, std::string>> out;	// binary, data
	size_t unhandled = 0;		// its messages in m_Events
	bool closing = false;		// nothing goes in or out any more
	bool ended = false;			// the end of its login is in m_Events
	bool revoked = false;		// its messages in m_Events do not count any more
	uint16_t code = WS_AWAY;
	const char *reason = "";
	std::map<std::string, std::chrono::steady_clock::time_point> reported;	// when the log said it last
};

////////////////////////////////////////////////////////////////////////////////////////
// start, stop, reload

bool CServiceHub::Start(void)
{
	Load();
	if (m_Enabled)
		m_Future = std::async(std::launch::async, &CServiceHub::Thread, this);
	return false;
}

void CServiceHub::Stop(void)
{
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Stop = true;
	}
	m_Wake.notify_all();
	if (m_Future.valid())
		m_Future.get();
}

void CServiceHub::Reload(void)
{
	Load();
	if (m_Enabled && !m_Future.valid())
		m_Future = std::async(std::launch::async, &CServiceHub::Thread, this);
	auto &listener = CNotifierManager::Instance();
	if (m_Enabled && !listener.IsRunning())
		std::cerr << "Services: the WebSocket does not run, no program can connect; it starts only with urfd" << std::endl;
	listener.Wake();	// for the connections to close
}

void CServiceHub::Load(void)
{
	const nlohmann::json config = g_Configure.GetData().value(g_Keys.service.sections, nlohmann::json::object());
	const std::string modules = g_Configure.GetString(g_Keys.modules.modules);
	std::lock_guard<std::mutex> lock(m_Mutex);
	std::map<std::string, std::shared_ptr<const SService>> services;
	std::string names;
	for (const auto &[id, keys] : config.items())
	{
		const auto old = m_Services.find(id);
		if (old != m_Services.end() && m_Config[id] == keys)
			services[id] = old->second;
		else
		{
			auto service = std::make_shared<SService>();
			ServiceRemarks errors, warnings;
			if (!ParseService(id, keys.get<ServiceKeys>(), modules, *service, errors, warnings))	// ReadData has checked it
				continue;
			services[id] = service;
		}
		names += (names.empty() ? "" : ", ") + id;
	}
	if (!names.empty() || m_Enabled)
		std::cout << "Services: " << (names.empty() ? "none" : names) << std::endl;
	for (const auto &[id, conn] : m_Logins)
	{
		const auto it = services.find(id);
		if (it != services.end() && it->second == conn->service)
			continue;
		conn->revoked = true;
		Close(*conn, WS_POLICY, "the service was changed");
	}
	m_Config = config;
	m_Services.swap(services);
	m_Pause.Clear();	// perhaps the token here was the wrong one
	m_Enabled = !m_Services.empty();
}

////////////////////////////////////////////////////////////////////////////////////////
// from any thread

std::shared_ptr<const SService> CServiceHub::Find(uint32_t number) const
{
	if (!m_Enabled)
		return nullptr;
	std::lock_guard<std::mutex> lock(m_Mutex);
	for (const auto &[id, service] : m_Services)
		for (const uint32_t n : service->numbers)
			if (n == number)
				return service;
	return nullptr;
}

std::shared_ptr<const SService> CServiceHub::Find(const std::string &name) const
{
	if (!m_Enabled || name.empty())
		return nullptr;
	std::lock_guard<std::mutex> lock(m_Mutex);
	for (const auto &[id, service] : m_Services)
		if (service->name == name && (service->text || service->voice))	// else it is only what the dashboard shows
			return service;
	return nullptr;
}

bool CServiceHub::IsConnected(const std::string &id) const
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	const auto it = m_Logins.find(id);
	return it != m_Logins.end() && !it->second->closing;
}

std::vector<CServiceHub::SNumber> CServiceHub::GetNumbers(void) const
{
	std::vector<SNumber> list;
	std::lock_guard<std::mutex> lock(m_Mutex);
	for (const auto &[id, service] : m_Services)
	{
		const auto it = m_Logins.find(id);
		if (service->text || service->voice)
			for (const uint32_t n : service->numbers)
				list.push_back({ n, service->name.empty() ? id : service->name, it != m_Logins.end() && !it->second->closing });
	}
	return list;
}

void CServiceHub::Report(uint32_t login, const std::string &what)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	const auto it = std::find_if(m_Logins.begin(), m_Logins.end(), [login](const auto &l) { return l.second->login == login; });
	if (it == m_Logins.end())
		return;
	const auto now = std::chrono::steady_clock::now();
	const auto last = it->second->reported.find(what);
	if (last != it->second->reported.end() && now - last->second < kReportAgain)
		return;
	it->second->reported[what] = now;
	std::cerr << "Service " << it->first << ": " << what << std::endl;
}

bool CServiceHub::Send(uint32_t login, const nlohmann::json &message)
{
	if (message["type"] == "error")
		Report(login, "error: " + message.value("reason", ""));
	return Queue(login, ServiceText(message), false);
}

void CServiceHub::SendAll(bool SService::*right, const nlohmann::json &message)
{
	std::vector<uint32_t> logins;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		for (const auto &l : m_Logins)
			if (*l.second->service.*right)
				logins.push_back(l.second->login);
	}
	for (const auto login : logins)
		Send(login, message);
}

bool CServiceHub::SendAudio(uint32_t login, uint32_t call, const int16_t *pcm)
{
	return Queue(login, ServiceAudio(call, pcm), true);
}

bool CServiceHub::Queue(uint32_t login, std::string &&data, bool binary)
{
	bool queued;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		const auto it = std::find_if(m_Logins.begin(), m_Logins.end(), [login](const auto &l) { return l.second->login == login; });
		if (it == m_Logins.end() || it->second->closing)
			return false;
		SConn &conn = *it->second;
		queued = conn.out.size() < kQueue;
		if (queued)
			conn.out.emplace_back(binary, std::move(data));
		else
			Close(conn, WS_POLICY, "too slow");
	}
	CNotifierManager::Instance().Wake();
	return queued;
}

nlohmann::json CServiceHub::GetStatus(void) const
{
	nlohmann::json list = nlohmann::json::array();
	std::lock_guard<std::mutex> lock(m_Mutex);
	for (const auto &[id, service] : m_Services)
	{
		const auto it = m_Logins.find(id);
		list.push_back({ { "name", id }, { "connected", it != m_Logins.end() && !it->second->closing }, { "allow", service->Allow() } });
	}
	return list;
}

void CServiceHub::SetHandler(const std::string &type, Handler handler)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Handlers[type] = std::move(handler);
}

void CServiceHub::SetAudioHandler(std::function<void(const SService &, uint32_t, uint32_t, const int16_t *)> handler)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_AudioHandler = std::move(handler);
}

void CServiceHub::SetGoneHandler(std::function<void(const SService &)> handler)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_GoneHandler = std::move(handler);
}

////////////////////////////////////////////////////////////////////////////////////////
// the listener's thread

CServiceHub::Conn CServiceHub::Opened(const std::string &addr, bool local)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (!m_Enabled || m_Open >= m_Services.size() + kWaiting)
	{
		if (m_Enabled && RejectLog("Services: too many connections", addr))
			std::cerr << "Services: connection from " << addr << " refused: too many connections" << std::endl;
		return nullptr;
	}
	m_Open++;
	return std::make_shared<SConn>(addr, local);
}

void CServiceHub::Closed(const Conn &conn)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Open--;
	conn->closing = true;
	End(conn);
}

void CServiceHub::Close(SConn &conn, uint16_t code, const char *reason)
{
	if (conn.closing)
		return;
	conn.closing = true;
	conn.code = code;
	conn.reason = reason;
	conn.out.clear();
}

// once for a login, in the listener's thread: what the program sent before stands before it in
// m_Events, and the next login of the service after it
void CServiceHub::End(const Conn &conn)
{
	if (!conn->service || conn->ended)
		return;
	conn->ended = true;
	m_Logins.erase(conn->service->id);
	std::cout << "Service " << conn->service->id << " disconnected" << (*conn->reason ? std::string(" (") + conn->reason + ")" : "") << std::endl;
	m_Events.push_back({ EEvent::gone, conn, nullptr, "" });
	m_Wake.notify_one();
}

bool CServiceHub::Refuse(const Conn &conn, uint16_t code, const char *reason)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (!conn->service && RejectLog("Services: connections without a login", conn->addr))
		std::cerr << "Services: connection from " << conn->addr << " closed before a login: " << reason << std::endl;
	Close(*conn, code, reason);
	End(conn);
	return false;
}

bool CServiceHub::Received(const Conn &conn, bool binary, const char *data, size_t len, bool last)
{
	bool loggedIn;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		if (conn->closing)
			return false;
		loggedIn = nullptr != conn->service;
	}
	switch (conn->input.Add(binary, data, len, last))
	{
	case CServiceInput::EState::more:
		return true;
	case CServiceInput::EState::toolong:
		return Refuse(conn, WS_TOOLONG, "message too long");
	case CServiceInput::EState::whole:
		break;
	}

	SEvent event { binary ? EEvent::audio : EEvent::text, conn, nullptr, conn->input.Take() };
	if (binary)
	{
		if (event.audio.size() != kServiceAudioLen)
			return Refuse(conn, WS_BROKEN, "binary message of a wrong length");
	}
	else
	{
		if (!ParseServiceText(event.audio, event.message))
			return Refuse(conn, WS_BROKEN, "no JSON object with a type");
		event.audio.clear();
	}
	const bool hello = !binary && event.message["type"] == "hello";
	if (!loggedIn)
		return hello ? Login(conn, event.message) : Refuse(conn, WS_POLICY, "hello comes first");
	if (hello)
		return true;

	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		if (conn->unhandled < kQueue)
		{
			conn->unhandled++;
			m_Events.push_back(std::move(event));
			m_Wake.notify_one();
			return true;
		}
	}
	return Refuse(conn, WS_POLICY, "too fast");
}

bool CServiceHub::Login(const Conn &conn, const nlohmann::json &hello)
{
	const auto field = [&](const char *key) { const auto it = hello.find(key); return it != hello.end() && it->is_string() ? it->get<std::string>() : std::string(); };
	const std::string id = field("service");
	std::unique_lock<std::mutex> lock(m_Mutex);
	const auto it = m_Services.find(id);
	const auto service = it != m_Services.end() ? it->second : nullptr;
	// for each service by itself: the programs of one host share its address, and one with a
	// wrong token must not keep the others out
	const std::string who = conn->addr + ' ' + (service ? id : "");
	const std::string log = "Service " + (service ? id + " " : "") + "login refused from " + conn->addr + ": ";
	const char *refused = nullptr;
	if (m_Pause.IsPaused(who))
	{
		refused = "too many attempts, try again later";
		if (RejectLog(("Service " + (service ? id + ": " : "") + "logins during the pause").c_str(), conn->addr))
			std::cerr << log << "pause after a wrong name or token, a reload ends it" << std::endl;
	}
	else if (!service || !SameSecret(field("token"), service->token))
	{
		m_Pause.Failed(who);
		refused = "login refused";	// not which of the two, that is for the log
		// a token has at least 16 characters: one given as the name does not get into the log
		std::cerr << log << (service ? "wrong token" : IsServiceId(id) && id.size() < 16 ? "no section [Service." + id + "]" : "no section [Service.<Name>] with the name it gave") << std::endl;
	}
	else if (service->credentials && !conn->local)
	{
		refused = "credentials need a direct connection from this host";
		if (RejectLog("Services: logins with credentials from another host", conn->addr))
			std::cerr << log << "Allow = credentials needs a direct connection from this host" << std::endl;
	}
	if (refused)
	{
		Close(*conn, WS_POLICY, refused);
		return false;
	}
	m_Pause.Passed(who);

	const auto old = m_Logins.find(id);
	const bool replaced = old != m_Logins.end();
	if (replaced)
	{
		const Conn first = old->second;
		Close(*first, WS_POLICY, "replaced by another login");
		End(first);
	}
	conn->service = service;
	conn->login = ++m_LastLogin;
	m_Logins[id] = conn;
	std::string rights;
	for (const auto &right : service->Allow())
		rights += (rights.empty() ? "" : ", ") + right;
	std::cout << "Service " << id << " connected from " << conn->addr << " (" << rights << ")" << std::endl;
	std::ostringstream version;
	version << g_Version;
	conn->out.emplace_back(false, ServiceText({ { "type", "welcome" }, { "version", 1 }, { "urfd", version.str() },
		{ "numbers", service->numbers }, { "allow", service->Allow() } }));
	m_Events.push_back({ EEvent::hello, conn, { { "type", "hello" } }, "" });
	m_Wake.notify_one();
	lock.unlock();
	if (replaced)
		CNotifierManager::Instance().Wake();	// for the first one
	return true;
}

bool CServiceHub::CheckHello(const Conn &conn)
{
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		if (conn->service)
			return true;
	}
	return Refuse(conn, WS_POLICY, "no hello");
}

CServiceHub::ETodo CServiceHub::Todo(const Conn &conn)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (conn->closing)
	{
		End(conn);
		return ETodo::close;
	}
	return conn->out.empty() ? ETodo::nothing : ETodo::write;
}

bool CServiceHub::Next(const Conn &conn, std::string &data, bool &binary)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (conn->closing)
		return false;
	data.clear();
	if (!conn->out.empty())
	{
		binary = conn->out.front().first;
		data = std::move(conn->out.front().second);
		conn->out.pop_front();
	}
	return true;
}

// both are set before the connection counts as closing and stay as they are then
uint16_t CServiceHub::CloseCode(const Conn &conn)
{
	return conn->code;
}

const char *CServiceHub::CloseReason(const Conn &conn)
{
	return conn->reason;
}

////////////////////////////////////////////////////////////////////////////////////////
// the hub's thread

void CServiceHub::Thread(void)
{
	SetThreadName("urfd-services");
	while (true)
	{
		SEvent event;
		{
			std::unique_lock<std::mutex> lock(m_Mutex);
			m_Wake.wait(lock, [this] { return m_Stop || !m_Events.empty(); });
			if (m_Stop)
				return;
			event = std::move(m_Events.front());
			m_Events.pop_front();
			if (EEvent::text == event.what || EEvent::audio == event.what)
			{
				event.conn->unhandled--;
				if (event.conn->revoked)
					continue;
			}
		}
		Handle(event);
	}
}

void CServiceHub::Handle(const SEvent &event)
{
	const SService &service = *event.conn->service;	// both stay as they are since the login
	const uint32_t login = event.conn->login;
	std::string type;
	try
	{
		if (EEvent::gone == event.what)
		{
			std::unique_lock<std::mutex> lock(m_Mutex);
			const auto handler = m_GoneHandler;
			lock.unlock();
			if (handler)
				handler(service);
		}
		else if (EEvent::audio == event.what)
		{
			std::unique_lock<std::mutex> lock(m_Mutex);
			const auto handler = m_AudioHandler;
			lock.unlock();
			uint32_t call;
			int16_t pcm[kServiceSamples];
			if (handler && ParseServiceAudio(event.audio, call, pcm))
				handler(service, login, call, pcm);
		}
		else
		{
			type = event.message["type"].get<std::string>();
			std::unique_lock<std::mutex> lock(m_Mutex);
			const auto it = m_Handlers.find(type);
			const Handler handler = it != m_Handlers.end() ? it->second : nullptr;
			lock.unlock();
			if (handler)
				handler(service, login, event.message);
			else
				Report(login, "ignored a message of an unknown type" + (IsServiceId(type) && type.size() < 16 ? ": " + type : ""));
		}
	}
	catch (const nlohmann::json::exception &)
	{
		nlohmann::json error = { { "type", "error" }, { "reason", type + ": a field of the wrong type" } };
		if (event.message.is_object() && event.message.contains("ref"))
			error["ref"] = event.message["ref"];
		Send(login, error);
	}
	catch (const std::exception &ex)
	{
		std::cerr << "Service " << service.id << ": " << (type.empty() ? "" : type + ": ") << ex.what() << std::endl;
	}
}
