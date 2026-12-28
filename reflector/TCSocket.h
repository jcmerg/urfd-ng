// urfd -- The universal reflector
// Copyright © 2024 Thomas A. Early N7TAE
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#pragma once

#include <array>
#include <string>
#include <cstdint>
#include <mutex>
#include <set>
#include <future>
#include <vector>
#include <functional>
#include <queue>
#include <memory>
#include <chrono>
#include <atomic>
#include <poll.h>

#include "IP.h"
#include "TCPacketDef.h"
#include "ConnLog.h"
#include "PrivateCode.h"
#include "WakeFd.h"

// what CTCServer::Receive() got
enum class ETCReceive { none, ping, packet };

class CTCSocket
{
public:
	CTCSocket() {}
	virtual ~CTCSocket();

	virtual bool Open(const std::string &address, const std::string &modules, uint16_t port) = 0;
	void Close(); // close all open sockets
	void Close(char module); // close a specific module
	void Close(int fd); // close a specific file descriptor

	// All bool functions, except Server Receive, return true if there was an error
	// connection: the module's connection it went out on (GetConnectionCount)
	bool Send(const STCPacket *packet, uint32_t *connection = nullptr);

	int GetFD(char module) const; // can return -1!
	char GetMod(int fd) const;
	const std::string &GetModules(void) const { return m_Modules; }
	bool IsModuleConnected(char module);
	// a module's wake (CTCServer, made by Open): signalled whenever the module's
	// connection changed (opened, closed, dropped), and by its codec thread's
	// pushes, so the thread waits on it and on the connection it saw, and takes a
	// new one; nullptr for none
	const CWakeFd *GetWake(char module) const;
	// counts every change of a module's connection (setPos): a reader sees one it
	// missed in between, a reconnect included
	uint32_t GetConnectionCount(char module) const;
	// shared secret of the transcoder link, empty for none; set it before Open()
	void SetPassword(const std::string &password) { m_Password = password; }

protected:
	bool receive(int fd, STCPacket *packet);
	// one lock per module, for its m_Pfd entry and the socket behind it: the codec
	// threads send and receive on it while the maintenance, admin and reload
	// threads probe, replace or close it. Created by Open, recursive as Send and
	// Receive close on an error
	void initLocks(void);
	std::unique_lock<std::recursive_mutex> lockPos(size_t pos) const { return std::unique_lock<std::recursive_mutex>(*m_Locks[pos]); }
	void closePos(size_t pos);
	void setPos(size_t pos, int fd);
	void wakePos(size_t pos) const;
	std::vector<struct pollfd> m_Pfd;
	// per module (as m_Pfd); made before any thread uses them and freed with this
	// object, so they need no lock (the codec threads end before: CReflector::Stop)
	std::vector<std::unique_ptr<CWakeFd>> m_Wake;
	std::vector<std::atomic<uint32_t>> m_Connections;	// per module, as m_Wake (made by Open)
	// per module, as m_Connections: the settings its tcd sent on this connection
	// (STCSettings), back to 0 with every change of the connection (setPos)
	// the gain (low byte, int8_t) and TC_SETTINGS_DMR_UNCHANGED, _NO_DSTAR and _NO_DMR (high byte) in one value
	std::vector<std::atomic<uint16_t>> m_YsfGain;
	// per module, as m_YsfGain: the release of its tcd from the settings (major,
	// minor, revision a byte each; 0: a tcd before 4.44.1), TCD_VERSION_NONE until
	// the first settings of a connection
	static constexpr uint32_t TCD_VERSION_NONE = 0xffffffffu;
	std::vector<std::atomic<uint32_t>> m_TcdVersion;
	std::vector<std::unique_ptr<std::recursive_mutex>> m_Locks;
	std::string m_Modules;
	std::string m_Password;
	// before every log line of this socket (CTCClient::SetName), empty for none
	std::string m_Prefix;
	// what opened, closed or was set, joined over the modules; written by the thread
	// that looks after the connections (TryAccept, ReConnect)
	CConnLog m_ConnLog;
	// a send that timed out (SO_SNDTIMEO): the connection is closed after this
	virtual void onSendTimeout(size_t pos);
	// true: Send() fails at once, without the socket (CTCClient: its reflector hung)
	virtual bool sendBlocked() const { return false; }
};

class CTCServer : public CTCSocket
{
public:
	CTCServer() : CTCSocket(), m_ListenFd(-1) {}
	~CTCServer() { for (auto &p : m_Pending) close(p.fd); if (m_ListenFd >= 0) close(m_ListenFd); }
	bool Open(const std::string &address, const std::string &modules, uint16_t port);
	// a packet, a ping (a stream report among them, see TakeReports) or nothing;
	// fd: the module's connection afterwards, -1 for none
	// connection: the one it read from (GetConnectionCount)
	ETCReceive Receive(char module, STCPacket *packet, int ms, int *fd = nullptr, uint32_t *connection = nullptr);
	bool AnyAreClosed();
	// Non-blocking: poll listen socket for ms and accept any pending connections
	void TryAccept(int ms = 100);
	// which of the modules and private channels a tcd may connect for now (urfd:
	// [Transcoder] Modules and [Private], reloadable); without a filter all given to Open
	void SetAcceptFilter(std::function<bool(char)> filter) { m_Accept = filter; }
	// the stream reports tcd sent (STCReport, TCPacketDef.h) since the last call; they
	// come in as pings, which Receive() does not return
	struct SReport { char module; uint16_t streamid; STCReport report; };
	void TakeReports(std::vector<SReport> &reports) { std::lock_guard<std::mutex> lock(m_ReportMutex); reports.swap(m_Reports); }
	// dB (-24..12) the module's DN frames to YSF get: its tcd's OutputGainYSF less
	// its OutputGainDMR, 0 without a tcd or with one that sends none
	// same_mode: the frame came in as AMBE+2 (a DMR, YSF DN or NXDN source), which a
	// tcd with DmrGainMode = off passes on unchanged: 0 for it
	int GetYsfGain(char module, bool same_mode = false) const;
	// false when the module's tcd said it has no vocoder for the codec (D-Star or
	// DMR: TC_SETTINGS_NO_DSTAR, _NO_DMR), true otherwise
	// flags: NoVocoder() read before, for one decision with the same flags
	bool HasVocoder(char module, ECodecType codec) const { return HasVocoder(module, codec, NoVocoder(module)); }
	static bool HasVocoder(char, ECodecType codec, uint8_t flags)
	{
		return !(flags & (ECodecType::dstar == codec ? TC_SETTINGS_NO_DSTAR : ECodecType::dmr == codec ? TC_SETTINGS_NO_DMR : 0));
	}
	// the module's TC_SETTINGS_NO_DSTAR and _NO_DMR, 0 without a tcd or before its first settings
	uint8_t NoVocoder(char module) const;

private:
	// a new connection in its handshake, see TryAccept()
	struct SPending
	{
		int fd;
		CIp peer;
		char module;        // 0 until the module byte is in
		bool standby;       // a standby tcd: takes the module only while no other tcd has it
		uint8_t nonce[32];
		uint8_t answer[32];
		unsigned got;       // bytes of the answer so far
		bool ready;         // through the handshake, waits for its module's lock
		std::chrono::steady_clock::time_point deadline;
	};

	CIp m_Ip;
	std::mutex m_ReportMutex;
	std::vector<SReport> m_Reports;
	void KeepReport(const STCPacket &packet);
	void KeepSettings(size_t pos, const STCPacket &packet);
	void KeepVersion(size_t pos, uint32_t ver);
	// the tcd releases said so far (KeepVersion), for all modules
	std::mutex m_LoggedMutex;
	std::set<uint32_t> m_LoggedVersions;
	int m_ListenFd;
	std::function<bool(char)> m_Accept;
	std::vector<SPending> m_Pending;
	std::vector<bool> m_Standby;	// per module: the connection is a standby tcd's
	// per module: when its connection last brought a packet, and whether it brought a
	// ping yet. A tcd of 0.22.8 or later pings every module's connection every 5 s
	// (0.22.9: and right after connecting, so it is watched from the start), one
	// before only the first: AnyAreClosed() closes a connection that pinged and
	// then went quiet (a hung tcd, its kernel still answering the TCP keepalive)
	std::vector<std::chrono::steady_clock::time_point> m_LastRx;
	std::vector<char> m_Pinged;	// not vector<bool>: its bits share words, each module is written under its own lock
	void heard(size_t pos, bool ping) { m_LastRx[pos] = std::chrono::steady_clock::now(); if (ping) m_Pinged[pos] = 1; }
	void acceptnew();
	bool advance(SPending &p);
	bool establish(SPending &p);
	bool droppedGone(SPending &p);
};

class CTCClient : public CTCSocket
{
public:
	CTCClient() : CTCSocket(), m_Port(0) {}
	~CTCClient() { if (m_ConnectWorker.valid()) m_ConnectWorker.wait(); for (auto &p : m_ConnectReady) close(p.second); }
	bool Open(const std::string &address, const std::string &modules, uint16_t port);
	// poll + ReadPolled, for one client on its own
	void Receive(std::queue<std::unique_ptr<STCPacket>> &queue, int ms);
	// appends a copy of this client's poll entries (one per module, revents 0), for a
	// poll() over several clients; ReadPolled() then gets this client's slice of it
	void PollFds(std::vector<struct pollfd> &out) const;
	// reads what poll() found on this client's slice (as many entries as PollFds added)
	void ReadPolled(const struct pollfd *pfds, std::queue<std::unique_ptr<STCPacket>> &queue);
	// puts the connections the connect worker made in place, tries again the modules
	// without one (on the worker: never blocks the caller on a host that does not
	// answer), and pings now and then
	void ReConnect();
	// "<name>: " before this client's log lines, none for an empty name; set it before Open()
	void SetName(const std::string &name) { m_Prefix = name.empty() ? std::string() : name + ": "; }
	// the modules of modules given to Open() that are standby (StandbyModules in tcd.ini):
	// taken only while no other tcd has them; set it before Open(). Private channels
	// (PrivateStandby) by their PrivateCode
	void SetStandby(const std::string &modules) { m_StandbyModules = modules; }
	bool IsStandby(char module) const { return std::string::npos != m_StandbyModules.find(module); }
	// ms a send to the reflector may block (SO_SNDTIMEO), then all its connections
	// are closed and made again; 0: none (the default, one reflector). Set it before Open()
	void SetSendTimeout(int ms) { m_SendTimeoutMs = ms; }
	// tcd with several reflectors: one that stopped reading does not hold up the others
	static constexpr int kMultiSendTimeoutMs = 500;
	// what OutputGainYSF differs from OutputGainDMR (dB, -24..12), for the reflector with every ping (STCSettings);
	// a change goes out with the next ReConnect()
	// dmr_unchanged: DmrGainMode = off (TC_SETTINGS_DMR_UNCHANGED)
	void SetYsfGain(int db, bool dmr_unchanged)
	{
		const uint8_t flags = dmr_unchanged ? TC_SETTINGS_DMR_UNCHANGED : 0;
		const bool gain = m_SendYsfGain.exchange(int8_t(db)) != int8_t(db);
		const bool flag = m_SendFlags.exchange(flags) != flags;
		if (gain || flag)
			m_SettingsChanged = true;
	}
	// the codecs tcd has no vocoder for (TC_SETTINGS_NO_DSTAR, _NO_DMR), with every
	// ping of a module; set it before Open()
	void SetNoVocoder(uint8_t flags) { m_SendNoVocoder = flags & (TC_SETTINGS_NO_DSTAR | TC_SETTINGS_NO_DMR); }
	// the same for one private channel; a change goes out with the next ReConnect()
	void SetPrivateNoVocoder(char code, uint8_t flags)
	{
		if (m_SendNoVocoderPrivate[PrivateIndex(code)].exchange(flags) != flags)
			m_SettingsChanged = true;
	}

protected:
	// virtual (CTCSocket): the first send that timed out marks the reflector as hung
	// (a hung process stops reading on all its connections): every Send() of this
	// client then fails at once, and ReConnect() closes all its connections
	void onSendTimeout(size_t pos);
	bool sendBlocked() const { return m_Hung.load(std::memory_order_relaxed); }
	std::atomic<bool> m_Hung { false };

private:
	std::string m_Address;
	uint16_t m_Port;
	std::string m_StandbyModules;
	int m_SendTimeoutMs = 0;
	std::vector<int> m_StandbyState;	// per module: 0 unknown, 1 another tcd has it, 2 refused (urfd too old?); the connect worker's
	// the reflector answers the connection for it ('S' or 'B'), and it is asked again
	// in the quiet round of ReConnect(): the standby modules and every private channel
	bool IsAsked(char module) const { return IsStandby(module) || IsPrivateCode(module); }
	void AskRound(const std::string &modules);
	bool ConnectReady(char module);
	// the modules without a connection are tried on a thread of their own, as trying
	// can take seconds (name lookup, connect, the reflector's answer) and must not hold
	// up the thread that reads the reflector; what it gets, ReConnect() puts in place
	std::future<void> m_ConnectWorker;
	std::mutex m_ConnectMutex;
	std::vector<std::pair<size_t, int>> m_ConnectReady;	// module position, its new socket
	// ReConnect()'s timing: the pings, the last round of the regular modules and of
	// the standby ones, and the wait before the next regular round
	std::chrono::steady_clock::time_point m_LastPing = std::chrono::steady_clock::now();	// not the wall clock: a step back stopped the pings
	std::chrono::steady_clock::time_point m_LastAttempt {};
	std::chrono::steady_clock::time_point m_LastStandby {};
	double m_BackoffSecs = 0.0;
	// fd: where the new socket goes instead of the module's entry (the connect worker)
	bool Connect(char module, bool blocking = false, int *fd_out = nullptr);
	bool authenticate(int fd, char module, bool quiet = false);
	void ping(char module);	// on the module's connection, if it has one
	std::atomic<int8_t> m_SendYsfGain { 0 };
	std::atomic<uint8_t> m_SendFlags { 0 };
	std::atomic<uint8_t> m_SendNoVocoder { 0 };
	std::array<std::atomic<uint8_t>, kMaxPrivate> m_SendNoVocoderPrivate {};
	std::atomic<bool> m_SettingsChanged { false };
};
