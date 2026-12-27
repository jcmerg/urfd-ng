#pragma once

// PrivateCalls -- private calls between two stations, beside the modules ([Private])
//
// g_Private knows where the stations are (CStationTable) and has private streams:
// a CPacketStream like a module's, with a PrivateCode as its module. A protocol
// opens one per transmission (Open) and keeps it in its m_Streams as any other; the
// stream's router gives its packets to the protocol of the called station alone,
// whose HandleQueue finds the PrivateCode as the packet's module and the target
// with GetRoute. Whatever goes wrong, a private call never goes to a module.
//
// Locks: the clients first, then m_Mutex here, never the other way round. m_Mutex is
// never held over a call into a protocol, the transcoder's sockets or a wait.
//
// The log is public (the admin page shows it live): its lines on private calls and
// messages name channel, protocols and reason, never an ID, a callsign or a client.
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <array>
#include <atomic>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "Callsign.h"
#include "PacketStream.h"
#include "PrivateCode.h"
#include "StationTable.h"

class CProtocol;

// Where a call goes; it does not change while the call lasts
struct SPrivateRoute
{
	// as the target's side knows them: DMR IDs for a DMR target, callsigns for an M17 one
	SStationId from, to;
	CCallsign fromCs, toCs;		// the caller's callsign and ID; toCs for M17 targets
	std::shared_ptr<CClient> source, target;
	uint8_t sourceSlot = 0, targetSlot = 0;	// 1 or 2, 0 for a client without slots
	CProtocol *protocol = nullptr;	// the target's
	uint64_t pair = 0;		// of the two stations, the same for both directions, never 0
};

class CPrivateCalls
{
public:
	// after the protocols are made; true on an error. Without [Private] Enable nothing
	// is made and no thread runs, until a reload switches it on
	bool Start(void);
	// ends its threads; before g_TCServer closes and the protocols go
	void Stop(void);
	void Reload(void);
	bool IsEnabled(void) const { return m_Enabled; }

	// a transmission of this station was accepted; call with the clients locked
	void Heard(const SStationId &, const CClient &, uint8_t slot);
	// Finds the target, takes both slots, opens the stream and takes the header; call
	// with the clients locked. nullptr: dropped and logged; the caller drops the rest
	// of that transmission, it opens nothing else
	std::shared_ptr<CPacketStream> Open(std::unique_ptr<CDvHeaderPacket> &, const SStationId &from, const SStationId &to, std::shared_ptr<CClient> source, uint8_t slot);
	// from CReflector::CloseStream, after the end of the stream went out; without the clients lock
	void Close(std::shared_ptr<CPacketStream>);
	// of the call on this channel, also for the packets of it still queued when it
	// closed; nullptr when its target is gone. From any thread
	std::shared_ptr<const SPrivateRoute> GetRoute(char code) const;
	// the target of a message, nullptr: none (logged); no stream, no slot taken. Only from
	// M17 to M17 so far, and with [Private] Messages on. A message that is dropped is not
	// remembered as a conversation. Call with the clients locked
	std::shared_ptr<const SPrivateRoute> FindMessageTarget(const SStationId &from, const SStationId &to, std::shared_ptr<CClient> source);
	// the client is about to be removed (CClients::RemoveClient calls it): the calls to
	// it end at once, those from it at its protocol's next CheckStreamsTimeout
	void ClientGone(const CClient &);
	// whether a tcd may connect for this channel: enabled and below [Private] Channels
	bool AcceptsChannel(char code) const { return m_Enabled && IsPrivateCode(code) && PrivateIndex(code) < m_Channels; }
	bool IsStreamIdOpen(uint16_t) const;

	// a callsign as SStationId has it: with an M17 suffix, without the module
	static std::string StationName(const CCallsign &);

private:
	struct SChannel
	{
		std::shared_ptr<CPacketStream> stream;	// made once (Enable), never changes after
		std::future<void> router;
		// the rest under m_Mutex
		std::shared_ptr<const SPrivateRoute> route;	// kept until the next call
		SStationId from, to;	// as the caller dialled
		bool open = false;
		bool gone = false;	// the target went: nothing goes out any more
		PrivateClock::time_point opened, closed;
	};

	bool Enable(void);
	void Disable(void);
	void RouterThread(int n);
	std::shared_ptr<SPrivateRoute> FindRoute(const char *what, const SStationId &from, const SStationId &to, const std::shared_ptr<CClient> &source, uint8_t slot);
	// each of these puts the client and slot it found into the route
	bool FindHeard(const SStationId &from, const SStationId &to, SPrivateRoute &route) const;
	static bool FindHotspot(const SStationId &to, SPrivateRoute &route);
	static bool FindM17Client(const std::string &name, SPrivateRoute &route);
	uint32_t HeardIdOf(const CCallsign &, uint32_t client) const;
	int PickStream(bool dmr, bool sameCodec) const;
	void Reached(const SPrivateRoute &, const SStationId &from, const SStationId &to, bool ended);	// under m_Mutex

	std::array<SChannel, kMaxPrivate> m_Channel;
	std::atomic<bool> m_Made { false };	// the streams and routers are there
	std::atomic<bool> m_Enabled { false };	// changes to false with the clients locked: no Open runs then
	std::atomic<bool> m_Messages { true };	// [Private] Messages
	std::atomic<int> m_Channels { 0 };	// [Private] Channels as they were made
	mutable std::mutex m_Mutex;
	CStationTable m_Table;	// under m_Mutex
	PrivateClock::time_point m_Purged;	// under m_Mutex
};
