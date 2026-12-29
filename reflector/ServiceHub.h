#pragma once

// ServiceHub -- the operator's own programs ([Service.<id>] in urfd.ini) and their connections
//
// A program connects to the path /service of the WebSocket listener (websocket_lws_notifier.h)
// and logs in with its first message:
//   {"type":"hello","version":1,"service":"<id>","token":"..."}
//   {"type":"welcome","version":1,"urfd":"...","numbers":[...],"allow":[...]}
// A wrong token, a broken message and a queue that is full end its connection, the reason is
// in the closing frame and the log; types nobody handles are ignored. A second login of a
// service takes the place of the first.
// The listener's thread checks and queues what comes in. The handlers are called one after the
// other by a thread of the hub's own, with no lock held, so they may wait for something. That
// thread runs since there was a service first. Sending only queues.
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

#include "LoginPause.h"
#include "ServiceMessage.h"

class CServiceHub
{
public:
	bool Start(void);	// true on an error
	void Stop(void);	// after the listener's; no handler runs any more when it is back
	// urfd.ini was read again: a service that was changed or removed is disconnected, what it
	// sent and nobody has handled yet does not count any more
	void Reload(void);

	// from any thread, also with the clients locked
	bool IsEnabled(void) const { return m_Enabled; }	// there is a service
	// configured, connected or not; the name in upper case
	std::shared_ptr<const SService> Find(uint32_t number) const;
	std::shared_ptr<const SService> Find(const std::string &name) const;
	bool IsConnected(const std::string &id) const;
	// what can be called or texted, for a protocol's contact list; a service without a Name has its id there
	struct SNumber
	{
		uint32_t number;
		std::string name;
		bool connected;
	};
	std::vector<SNumber> GetNumbers(void) const;
	// To the login a handler was called for, never to a later one of the same service. false
	// when that is over, or too slow, which ends its connection
	bool Send(uint32_t login, const nlohmann::json &message);
	// To the log, for the operator: what the program was refused. An error that is sent gets
	// there by itself. The same thing once an hour, and again after the next login; it must have
	// no text, position or token
	void Report(uint32_t login, const std::string &what);
	// to every service that is logged in and has this right
	void SendAll(bool SService::*right, const nlohmann::json &message);
	bool SendAudio(uint32_t login, uint32_t call, const int16_t *pcm);	// 160 samples
	// for the admin socket: name, connected, rights
	nlohmann::json GetStatus(void) const;

	// At any time; nullptr takes one away. The hub checks no right: a handler looks whether
	// the service has the one it needs. "hello" is called after a login (without the token),
	// before anything else of that connection, the gone handler after everything else of it.
	// login: the number of that login, for Send.
	// A field of the wrong type (an exception of nlohmann::json) is answered with an error.
	using Handler = std::function<void(const SService &, uint32_t login, const nlohmann::json &)>;
	void SetHandler(const std::string &type, Handler handler);
	void SetAudioHandler(std::function<void(const SService &, uint32_t login, uint32_t call, const int16_t *pcm)> handler);
	void SetGoneHandler(std::function<void(const SService &)> handler);

	// ---- for the listener, in its thread only
	struct SConn;
	using Conn = std::shared_ptr<SConn>;
	static constexpr unsigned kHelloSeconds = 5;
	// addr: for the log and the pause after a wrong token; local: from loopback, itself or its proxy
	Conn Opened(const std::string &addr, bool local);	// nullptr: refused
	void Closed(const Conn &conn);
	// a piece of a message; false: close the connection
	bool Received(const Conn &conn, bool binary, const char *data, size_t len, bool last);
	// kHelloSeconds are over; false: close the connection
	bool CheckHello(const Conn &conn);
	enum class ETodo { nothing, write, close };
	ETodo Todo(const Conn &conn);
	// the next message to write, empty when there is none; false: close the connection
	bool Next(const Conn &conn, std::string &data, bool &binary);
	// for the closing frame
	static uint16_t CloseCode(const Conn &conn);
	static const char *CloseReason(const Conn &conn);

private:
	enum class EEvent { hello, text, audio, gone };
	struct SEvent
	{
		EEvent what;
		Conn conn;
		nlohmann::json message;
		std::string audio;
	};

	void Load(void);
	void Thread(void);
	void Handle(const SEvent &event);
	bool Login(const Conn &conn, const nlohmann::json &hello);
	bool Queue(uint32_t login, std::string &&data, bool binary);
	// closes it with a reason; false, for Received
	bool Refuse(const Conn &conn, uint16_t code, const char *reason);
	// these with m_Mutex held
	void Close(SConn &conn, uint16_t code, const char *reason);
	void End(const Conn &conn);

	std::atomic<bool> m_Enabled { false };
	std::future<void> m_Future;
	CLoginPause m_Pause;

	mutable std::mutex m_Mutex;	// held shortly, never by a handler's call
	std::condition_variable m_Wake;
	// all of these under m_Mutex
	bool m_Stop = false;
	nlohmann::json m_Config = nlohmann::json::object();	// the sections as read
	std::map<std::string, std::shared_ptr<const SService>> m_Services;	// by id
	std::map<std::string, Conn> m_Logins;	// by id, until the listener has taken note of the end
	uint32_t m_LastLogin = 0;
	unsigned m_Open = 0;		// connections, logged in or not
	std::deque<SEvent> m_Events;
	std::map<std::string, Handler> m_Handlers;
	std::function<void(const SService &, uint32_t, uint32_t, const int16_t *)> m_AudioHandler;
	std::function<void(const SService &)> m_GoneHandler;
};
