#pragma once

//  Copyright © 2015 Jean-Luc Deltombe (LX3JL). All rights reserved.

// urfd -- The universal reflector
// Copyright © 2021 Thomas A. Early N7TAE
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

#include "UDPSocket.h"
#include "PacketStream.h"
#include "DVHeaderPacket.h"
#include "DVFramePacket.h"
#include "StationTable.h"
#include "PrivateCalls.h"
#include <poll.h>
#include <deque>
#include <set>
#include <unordered_set>
#include <string>
#include <unordered_map>
#include <chrono>
#include <vector>
#include <cstring>
#include <shared_mutex>
#include <mutex>
#include <condition_variable>

#include "WakeFd.h"

////////////////////////////////////////////////////////////////////////////////////////

// DMR defines
// slot n'
#define DMR_SLOT1                       1
#define DMR_SLOT2                       2
// call type
#define DMR_GROUP_CALL                  0
#define DMR_PRIVATE_CALL                1
// frame type
#define DMR_FRAMETYPE_VOICE             0
#define DMR_FRAMETYPE_VOICESYNC         1
#define DMR_FRAMETYPE_DATA              2
#define DMR_FRAMETYPE_DATASYNC          3
// data type
#define DMR_DT_VOICE_PI_HEADER          0
#define DMR_DT_VOICE_LC_HEADER          1
#define DMR_DT_TERMINATOR_WITH_LC       2
#define DMR_DT_CSBK                     3
#define DMR_DT_DATA_HEADER              6
#define DMR_DT_RATE_12_DATA             7
#define DMR_DT_RATE_34_DATA             8
#define DMR_DT_IDLE                     9
#define DMR_DT_RATE_1_DATA              10
// CRC masks
#define DMR_VOICE_LC_HEADER_CRC_MASK    0x96
#define DMR_TERMINATOR_WITH_LC_CRC_MASK 0x99
#define DMR_PI_HEADER_CRC_MASK          0x69
#define DMR_DATA_HEADER_CRC_MASK        0xCC
#define DMR_CSBK_CRC_MASK               0xA5


////////////////////////////////////////////////////////////////////////////////////////
// class

class CProtocol
{
public:
	// constructor
	CProtocol();

	// destructor
	virtual ~CProtocol();

	// initialization
	virtual bool Initialize(const char *type, const EProtocol ptype, const uint16_t port, const bool has_ipv4, const bool has_ipv6);
	virtual void Close(void);
	// ends the task thread: out of its wait at once, then joined
	void StopTask(void);
	// lets the task thread run: Initialize starts it, but it waits for this until the
	// Initialize of the derived class has set up what the task reads (CProtocols)
	void Go(void);

	// get
	const CCallsign &GetReflectorCallsign(void)const { return m_ReflectorCallsign; }
	uint16_t GetPort(void) const { return m_Port; }

	// task
	void Thread(void);
	virtual void Task(void) = 0;

	// pass-through
	void Push(std::unique_ptr<CPacket> p);
	// wakes the task's wait, for work another thread left it (Push does it itself)
	void Wake(void);

	// protocol blocking (bidirectional, thread-safe for runtime changes)
	bool IsSourceBlocked(EProtocol src) const { std::shared_lock lk(m_BlockMutex); return m_BlockedSources.count(src) > 0; }
	// a call from one MMDVMClient connection blocked here by its name (MMDVMClient1 ... 9),
	// on top of the type; an MMDVMClient adds its rules for other connections
	virtual bool IsSourceClientBlocked(const CClient &client) const;
	void SetSourceBlocked(EProtocol src)      { std::unique_lock lk(m_BlockMutex); m_BlockedSources.insert(src); }
	void ClearSourceBlocked(EProtocol src)    { std::unique_lock lk(m_BlockMutex); m_BlockedSources.erase(src); }
	std::set<EProtocol> GetBlockedSources() const { std::shared_lock lk(m_BlockMutex); return m_BlockedSources; }
	// one MMDVMClient connection (1 to 9) as a blocked source
	bool IsMmdvmConnectionBlocked(unsigned n) const { std::shared_lock lk(m_BlockMutex); return m_BlockedMmdvm.count(n) > 0; }
	void SetMmdvmConnectionBlocked(unsigned n)      { std::unique_lock lk(m_BlockMutex); m_BlockedMmdvm.insert(n); }
	void ClearMmdvmConnectionBlocked(unsigned n)    { std::unique_lock lk(m_BlockMutex); m_BlockedMmdvm.erase(n); }
	std::set<unsigned> GetBlockedMmdvm() const      { std::shared_lock lk(m_BlockMutex); return m_BlockedMmdvm; }
	void ResetBlocksToDefault()               { std::unique_lock lk(m_BlockMutex); m_BlockedSources = m_ConfigBlockedSources; m_BlockedMmdvm = m_ConfigBlockedMmdvm; }
	void SaveBlockDefaults()                  { std::unique_lock lk(m_BlockMutex); m_ConfigBlockedSources = m_BlockedSources; m_ConfigBlockedMmdvm = m_BlockedMmdvm; }
	// the BlockProtocols list under key: protocol names, "MMDVMClient" for every
	// MMDVMClient connection, "MMDVMClient1" ... "MMDVMClient9" for one of them
	void ParseBlockProtocols(const std::string &key, const std::string &label);
	// the MMDVMClient connection this is (1 to 9), 0 for every other protocol
	virtual unsigned GetMmdvmConnection(void) const { return 0; }
	EProtocol GetProtocolType(void) const { return m_ProtocolType; }
	// its frames carry DMR bursts (EMB and embedded LCs)
	bool IsDmrProtocol(void) const { return m_ProtocolType == EProtocol::dmrmmdvm || m_ProtocolType == EProtocol::dmrplus || m_ProtocolType == EProtocol::mmdvmclient || m_ProtocolType == EProtocol::openbridge; }
	// OnDvFramePacketIn reads a DMR radio's GPS from its frames' embedded LCs;
	// a plugin whose frames carry DMR bursts overrides it to return true
	virtual bool ReadsDmrGps(void) const { return IsDmrProtocol(); }
	// the voice codec a plugin's protocol sends and takes (ECodecType::dmr for DMR
	// bursts, dstar, p25, ...): the router gives it and takes from it the streams
	// as to a built-in protocol of that codec (Reflector.cpp), without a transcoder
	// only those of its codec. ECodecType::none, the default: every stream as it
	// comes, and its streams go everywhere (as before 4.48.2)
	virtual ECodecType GetCodec(void) const { return ECodecType::none; }
	// whether this protocol blocks what goes to the other (BlockProtocols), by its
	// type or, for one MMDVMClient connection, by its name
	bool BlocksTarget(const CProtocol &dst) const
	{
		const unsigned n = dst.GetMmdvmConnection();
		return IsSourceBlocked(dst.GetProtocolType()) || (n && IsMmdvmConnectionBlocked(n));
	}

	// private calls and messages (g_Private, PrivateCalls.h). A protocol that carries
	// them calls g_Private.Heard for every transmission it accepted, opens a private one
	// with g_Private.Open and keeps it in m_Streams, and sends the packets whose module
	// is a PrivateCode to the target of g_Private.GetRoute alone. One that does not
	// override these three takes no part and never gets such a packet
	virtual bool CarriesPrivate(void) const { return false; }
	// These are called from the thread of the caller's protocol, which has the
	// clients locked. So they may touch the clients (g_Reflector.GetLockedClients(),
	// never GetClients()) and what is under the clients lock everywhere, constants,
	// atomics and data under a lock of its own that is never held while waiting for the
	// clients; not m_Streams, sockets or anything else of this protocol's thread, and of
	// g_Private only GetRoute, IsOpen and IsEnabled. They must not wait, all protocols wait
	// for the clients meanwhile.
	// Whether the slot (1, 2, 0: no slots) takes a private call of this pair now
	// (SPrivateRoute::pair), and take it. own: the client itself talks there, which
	// always wins
	virtual bool TakePrivateSlot(CClient & /*client*/, uint8_t /*slot*/, char /*code*/, uint64_t /*pair*/, bool /*own*/) { return false; }
	// whether TakePrivateSlot would take a call that comes to the client now
	virtual bool IsPrivateSlotFree(CClient & /*client*/, uint8_t /*slot*/, uint64_t /*pair*/) const { return true; }
	// a client this id could have without having been heard, and its slot; nullptr for none
	virtual std::shared_ptr<CClient> FindStation(const SStationId &, uint8_t & /*slot*/) { return nullptr; }
	// a link to another network: the client through which a station known nowhere is called, and
	// the slot; nullptr for none, one that is down or carries no private calls
	virtual std::shared_ptr<CClient> LinkClient(uint8_t & /*slot*/) { return nullptr; }
	// that link's PrivateIds (CPrivateIds::Match), and whether it takes stations known nowhere
	// that are on no link's list (not with PrivateCalls = in)
	virtual int MatchPrivateId(uint32_t /*dmrid*/) const { return 0; }
	virtual bool TakesUnknown(void) const { return true; }
	// whether that is a link to the same network: a number of the network is reached through both
	virtual bool IsSameNetwork(const CProtocol &) const { return false; }

	// text messages from and to other protocols: one that reads its own and has DeliverText,
	// with HandleTexts in its task. Between two CDmrPrivateProtocol only for a radio of another format
	virtual bool CarriesTexts(void) const { return false; }
	// whether a text waits for the slot while a message between the same two (pair) has it, in
	// either direction; with the clients locked, as TakePrivateSlot
	virtual bool WaitsForSlot(const CClient & /*client*/, uint8_t /*slot*/, uint64_t /*pair*/) const { return false; }
	// a text for a client of this protocol, from the thread of the caller's; false: too many
	// wait already, nothing is logged
	bool PushText(const SPrivateText &);
	// texts to a talkgroup: one that has DeliverGroupText, with HandleTexts in its task
	virtual bool TakesGroupTexts(void) const { return false; }

protected:
	// gives one to every protocol that takes them, its own as well; from any thread
	void SpreadGroupText(const SGroupText &) const;
	virtual void DeliverGroupText(const SGroupText &) {}
	// stream helpers
	virtual void OnDvFramePacketIn(std::unique_ptr<CDvFramePacket> &, const CIp * = nullptr);

	// stream handle helpers
	// the stream with this id owned by Ip (nullptr: none found); there is no
	// default, a call without an owner found nothing ever
	std::shared_ptr<CPacketStream> GetStream(uint16_t, const CIp *);
	void CheckStreamsTimeout(void);
	void CloseStreamsOf(const CIp &, bool privateOnly = false);
	using StreamMap = std::unordered_map<uint16_t, std::shared_ptr<CPacketStream>>;
	StreamMap::iterator CloseStreamAt(StreamMap::iterator it);
	// the private transmissions coming in, until STREAM_TIMEOUT after their last packet:
	// one is opened once, at its first packet. What still comes when it was refused, cut
	// or has ended is dropped. By the stream id as it is on the wire
	struct SPrivateIn {
		CIp ip;
		uint8_t slot;
		uint32_t id;
		CTimer lastPacket;
	};
	std::vector<SPrivateIn> m_PrivateIn;
	// whether a packet is of one of them
	bool IsPrivateIn(const CIp &, uint8_t slot, uint32_t id);
	// a stream left m_Streams: what a protocol keeps per stream id goes with it
	virtual void StreamClosed(uint16_t streamid);
	// stream ids for peers whose packets carry none (DMR+, YSF, NXDN, P25, USRP),
	// one per transmission as with the other protocols (the transcoder's answers
	// and reports, the last heard and loop checks tell them apart): the one of the
	// peer's open stream, 0 for none; a new one for a transmission that opens,
	// the same until a stream of this protocol closes (a talker refused again and
	// again is logged once); and the open one, else a new one
	uint16_t OpenStreamIdOf(const CIp &ip) const { uint16_t sid = 0; OpenStreamOf(ip, &sid); return sid; }
	// the stream the peer at ip owns (one at a time: OpenStream makes its client the master)
	std::shared_ptr<CPacketStream> OpenStreamOf(const CIp &ip, uint16_t *sid = nullptr) const;
	uint16_t NewStreamId(const CIp &ip);
	// a protocol that counts its own ids takes the next one not taken (next: the
	// next candidate); after 256 tries the last one, all of them taken
	bool StreamIdTaken(uint16_t id) const;
	// open here, or closed lately (its end may still be on its way out)
	bool StreamIdLive(uint16_t id) const;
	template <typename F> uint16_t FreeStreamId(F next) const
	{
		uint16_t id = next();
		for (int n = 0; n < 255 && StreamIdTaken(id); n++)
			id = next();
		return id;
	}
	uint16_t PeerStreamId(const CIp &ip) { const uint16_t sid = OpenStreamIdOf(ip); return sid ? sid : NewStreamId(ip); }
	uint16_t m_StreamIdSeed = 0;
	// once per stream id and peer: whether this id of this peer is new to the log
	// of kind (an orphan, a late entry), for the protocol's thread alone
	bool LogOnce(int kind, const CIp &ip, uint16_t id);
	std::unordered_map<uint64_t, uint16_t> m_Logged;
	// streams whose last packet was pushed (P25 TDU, USRP unkey): what comes after
	// it until the stream closes is dropped
	std::unordered_set<uint16_t> m_EndedStreams;

	// queue helper
	virtual void HandleQueue(void) = 0;
	// the texts of PushText on this protocol's thread. One that cannot go any more is dropped,
	// each of the others goes to DeliverText, without the clients lock
	void HandleTexts(void);
	virtual void DeliverText(const SPrivateText &) {}
	static constexpr size_t kMaxTexts = 8;

	// keepalive helpers
	virtual void HandleKeepalives(void) = 0;

	// syntax helper
	bool IsNumber(char) const;
	bool IsLetter(char) const;
	bool IsSpace(char) const;

	// a 16 bit value of a packet as it is stored there (e.g. a D-Star stream id),
	// at any offset: no unaligned load
	static uint16_t ReadU16(const uint8_t *p) { uint16_t v; memcpy(&v, p, sizeof(v)); return v; }

	// D-Star connectors: the remote reflector with a module for RPT2 of what is sent
	// to it ("XRF001 C"), as a gateway does: the callsign it announced, else the
	// first label of its host name when that is a callsign, else our own
	static CCallsign RemoteReflectorCallsign(const std::string &announced, const std::string &host, const CCallsign &own, char module);

	// dmr DstId to Module helper
	virtual char DmrDstIdToModule(uint32_t) const;
	virtual uint32_t ModuleToDmrDestId(char) const;

	// how long the task may wait for a packet, in ms (PROTOCOL_TICK, PROTOCOL_IDLE_WAIT)
	virtual int WaitTime(void) const;
	bool Wait(int fd4, int fd6, int time_ms, bool &ready4, bool &ready6);
	// waits for any of fds (POLLIN and the like, their revents set) or the queue,
	// at most time_ms; true when one of fds is ready
	bool WaitFor(std::vector<struct pollfd> &fds, int time_ms);
	// an IPv6 socket is open (IPv6Binding set): links may go to IPv6 hosts
	bool HasSocket6(void) const { return m_Socket6.GetSocket() >= 0; }
	// IPv6Binding is set: the protocols open an IPv6 socket (also before
	// Initialize, while a client reads its links)
	static bool UsesIPv6(void);
	bool Receive6(CBuffer &buf, CIp &Ip, int time_ms);
	bool Receive4(CBuffer &buf, CIp &Ip, int time_ms);
	bool ReceiveDS(CBuffer &buf, CIp &Ip, int time_ms);

	void Send(const CBuffer &buf, const CIp &Ip) const;
	void Send(const char    *buf, const CIp &Ip) const;
	void Send(const CBuffer &buf, const CIp &Ip, uint16_t port) const;
	void Send(const char    *buf, const CIp &Ip, uint16_t port) const;
	void Send(const SM17Frame &frame, const CIp &Ip) const;
	// the addresses of a protocol's clients linked to a module and not streaming in,
	// taken under the clients lock: send to them after it, as sending with the lock
	// held stalls all other protocols
	std::vector<CIp> Listeners(EProtocol protocol, char module, bool peers = true) const;	// peers: also interlinked reflectors
	// several datagrams, each to its address, in few system calls (sendmmsg)
	void Send(const std::vector<std::pair<const CBuffer *, CIp>> &out) const;
	// one datagram to several addresses
	void Send(const CBuffer &buf, const std::vector<CIp> &ips) const;
	void Send(const std::vector<std::pair<CBuffer, CIp>> &out) const;
#ifdef DEBUG
	void Dump(const char *title, const uint8_t *data, int length);
#endif

	// socket
	CUdpSocket m_Socket4;
	CUdpSocket m_Socket6;

	// streams
	StreamMap m_Streams;

	// queue, and what wakes the receive wait when it got a packet
	CSafePacketQueue<std::unique_ptr<CPacket>> m_Queue;
	CWakeFd m_QueueWake;
	std::mutex m_TextMutex;	// held alone
	std::deque<SPrivateText> m_Texts;	// under m_TextMutex
	std::deque<SGroupText> m_GroupTexts;	// the same

	// thread
	std::atomic<bool> keep_running;
	std::future<void> m_Future;
	std::mutex m_GoMutex;
	std::condition_variable m_GoCv;
	bool m_Go = false;	// under m_GoMutex

	// identity
	CCallsign       m_ReflectorCallsign;

	// protocol type and blocking
	EProtocol m_ProtocolType = EProtocol::none;
	mutable std::shared_mutex m_BlockMutex;
	std::set<EProtocol> m_BlockedSources;
	std::set<EProtocol> m_ConfigBlockedSources;  // startup defaults for reset
	std::set<unsigned> m_BlockedMmdvm, m_ConfigBlockedMmdvm;	// single MMDVMClient connections

	// data
	uint16_t m_Port;
	// debug
	CTimer      m_DebugTimer;

private:
	int PollWithQueue(struct pollfd *fds, nfds_t n, int time_ms);
};
