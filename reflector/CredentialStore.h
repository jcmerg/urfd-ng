#pragma once

// CredentialStore -- logins of the MMDVM and SVXServer servers (and of plugins) from a
// database: SQLite, MySQL/MariaDB or PostgreSQL, or from a program of the operator
// ([Credentials] in urfd.ini)
//
// The users in urfd.ini stay valid and are checked first, by each protocol.
// Only a user that is not in the ini file is looked up here. A looked-up login
// (or the fact that there is none) stays in an LRU cache for CacheTTL
// (NegativeTTL) seconds, so a login does not hit the database every time.
// The admin socket flushes the cache, and so does a reload (SIGHUP).
//
// The protocols authenticate with a challenge and response (SHA-256,
// HMAC-SHA1), so the database holds the passwords as plain text.
//
// One table, by default urfd_credentials:
//   service  'mmdvm', 'svx' or the one of a plugin
//   username the DMR ID (MMDVM, base ID without the hotspot suffix) or the
//            callsign (SVXServer)
//   password plain text; empty = any password (MMDVM only, as in the ini file)
//   callsign for a plugin's use, may be NULL
//   enabled  0 = the login is refused
// urfd creates the table when it does not exist and the database user may.
//
// The same backends read the table of [Access] (Access.h), by default urfd_access, on a
// connection of their own:
//   id          number of the row
//   who, mode, modules, listen, talk   text, as in Rule<n> of urfd.ini
//   valid_from, valid_until            text, UTC as from and until there, may be NULL
//   ip          text, may be NULL; a table without the column is read all the same
//   enabled     0 = the row does not count
//
// A lookup blocks the calling protocol thread for at most Timeout seconds,
// twice that when a connection broke (the query is tried once more). It runs on
// the protocol's own thread, so that protocol's audio waits as long; with the
// database down that is one connect attempt every CRED_RETRY_SECONDS.
// After a failed query the database is left alone for 10 seconds: logins in
// the cache still work (also expired ones), all others are refused.
//
// With Backend = api a program knows the logins, the service (ServiceHub.h) with the right to
// credentials (CredentialService.cpp):
//   {"type":"credential","ref":5,"service":"mmdvm","user":"1234567"}
//   {"type":"credential_result","ref":5,"found":true,"password":"...","callsign":"N0CALL"}
// Nobody waits for it: a lookup that is not in the cache asks it and is an error, the login's
// next try finds the answer. A protocol that knows the user before it needs the password asks
// earlier (Prefetch). While the program is gone logins in the cache still work (also expired
// ones). It manages the users itself: Store, Remove and List do nothing.
// Passwords are never in the log, an error or an answer to the admin socket.
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <cstdint>
#include <string>
#include <vector>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <chrono>
#include <unordered_map>

#include "AccessRules.h"
#include "ServiceMessage.h"

// the service a login is for: mmdvm, svx, or a plugin's own, e.g. ECredService("foo")
class ECredService
{
public:
	explicit ECredService(const std::string &name) : m_Name(name) {}
	const std::string &Name(void) const { return m_Name; }
	// a name as the table takes it: 1 to 16 lower case letters and digits
	static bool Valid(const std::string &name);

	static const ECredService mmdvm, svx;

private:
	std::string m_Name;
};

struct SCredential
{
	std::string password;
	std::string callsign;	// for a plugin, may be empty
};

struct SCredConfig
{
	std::string backend;	// "ini" (no database), "sqlite", "mysql", "postgresql", "api"
	std::string service;	// api: the program's id
	std::string path;		// SQLite file
	std::string host, database, user, password, table;
	unsigned port = 0;		// 0 = the client library's default
	unsigned timeout = 3;	// seconds, connect and query
	bool create = true;		// a SQLite file that does not exist
	unsigned cachettl = 300, negativettl = 60, cachesize = 1000;
};

constexpr size_t kMaxAccessRows = 10000;

// one database connection, not for several threads at once: the logins' is used under
// CCredentialStore's lock, the one of the rules by CAccess's thread only
class CCredentialBackend
{
public:
	virtual ~CCredentialBackend() {}
	virtual const char *Name(void) const = 0;
	virtual bool Connect(std::string &err) = 0;
	virtual void Disconnect(void) = 0;
	virtual bool IsConnected(void) const = 0;
	virtual bool CreateTable(std::string &err) = 0;
	// 1 = found, 0 = no such enabled login, -1 = database error
	virtual int Lookup(const std::string &service, const std::string &user, SCredential &cred, std::string &err) = 0;
	virtual bool Store(const std::string &service, const std::string &user, const SCredential &cred, std::string &err) = 0;
	// 1 = removed, 0 = not there, -1 = database error
	virtual int Remove(const std::string &service, const std::string &user, std::string &err) = 0;
	// username and callsign of the enabled logins of a service
	virtual bool List(const std::string &service, std::vector<std::pair<std::string, std::string>> &out, std::string &err) = 0;

	virtual bool CreateAccessTable(std::string &err) = 0;
	// the enabled rows in the order of their ids, one more than kMaxAccessRows at most
	virtual bool ListAccess(std::vector<SAccessRow> &out, std::string &err) = 0;

protected:
	static std::string AccessQuery(const std::string &table, bool ip);	// the columns in the order of SAccessRow; ip: the table has that one
};

// a backend by its name in urfd.ini; it and the factories: nullptr when urfd was built without that client library
std::unique_ptr<CCredentialBackend> NewCredentialBackend(const SCredConfig &cfg);
std::unique_ptr<CCredentialBackend> NewSqliteBackend(const SCredConfig &cfg);
std::unique_ptr<CCredentialBackend> NewMysqlBackend(const SCredConfig &cfg);
std::unique_ptr<CCredentialBackend> NewPgsqlBackend(const SCredConfig &cfg);

class CCredentialStore
{
public:
	enum class EResult { found, notfound, error };

	struct SStatus
	{
		std::string backend;
		bool connected;
		size_t cached;
		uint64_t hits, misses, errors;
	};

	// the backends this urfd was built with, e.g. "sqlite mysql postgresql"
	static std::string BuiltBackends(void);

	// false when the backend is not built in; a database that is down is no
	// error here, it is tried again on the next lookup
	bool Open(const SCredConfig &cfg);
	void Close(void);
	bool Enabled(void) const { return m_Backend != nullptr || m_ByProgram; }
	bool ByProgram(void) const { return m_ByProgram; }
	std::string GetProgram(void) const { return m_ByProgram ? m_Cfg.service : std::string(); }	// its id
	// the program with the right to credentials has logged in, 0: it is gone. On the hub's thread
	void OnService(uint32_t login);

	// a login has begun: the program is asked unless its answer is in the cache. Never waits,
	// does nothing with a database
	void Prefetch(const ECredService &service, const std::string &user);

	EResult Lookup(const ECredService &service, const std::string &user, SCredential &cred);
	const char *WhyError(void) const;	// for the log, after EResult::error
	bool Store(const ECredService &service, const std::string &user, const SCredential &cred);
	// 1 = removed, 0 = not there, -1 = database error
	int Remove(const ECredService &service, const std::string &user);
	bool List(const ECredService &service, std::vector<std::pair<std::string, std::string>> &out);

	void Flush(void);
	void Flush(const ECredService &service, const std::string &user);
	SStatus GetStatus(void) const;

	static const char *ServiceName(const ECredService &service) { return service.Name().c_str(); }

private:
	struct SEntry
	{
		std::string key;
		bool found;
		SCredential cred;
		std::chrono::steady_clock::time_point expires;
	};

	static std::string Key(const ECredService &service, const std::string &user);
	static bool ValidUser(const std::string &user);
	void CachePut(const std::string &key, bool found, const SCredential &cred);
	// with m_DbMutex held: connects if needed, false while the database rests
	bool Ready(std::string &err);
	void Failed(const std::string &what, const std::string &err);
	template <typename F> int Run(const char *what, F query);
	// CredentialService.cpp; Ask: unless the answer is in the cache, false when the program is
	// not connected
	void StartProgram(void);
	bool Ask(const ECredService &service, const std::string &user);
	void OnResult(const SService &, uint32_t login, const nlohmann::json &);

	SCredConfig m_Cfg;
	std::unique_ptr<CCredentialBackend> m_Backend;
	bool m_ByProgram = false;	// set by Open

	// LRU: the front is the most recently used
	mutable std::mutex m_CacheMutex;
	std::list<SEntry> m_Lru;
	std::unordered_map<std::string, std::list<SEntry>::iterator> m_Index;
	uint64_t m_Hits = 0, m_Misses = 0, m_Errors = 0;

	mutable std::mutex m_DbMutex;
	std::chrono::steady_clock::time_point m_RetryAt;

	// the program; taken before m_CacheMutex
	struct SQuestion { std::string key; std::chrono::steady_clock::time_point asked; };
	mutable std::mutex m_AskMutex;
	uint32_t m_Login = 0;		// 0: not connected
	uint64_t m_LastRef = 0;
	std::map<uint64_t, SQuestion> m_Asked;	// by ref, not answered yet
};
