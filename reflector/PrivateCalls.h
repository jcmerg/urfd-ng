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
// The log names both stations of a private call or message (SPrivateLog), and every one
// that is not delivered leaves a line with the reason. Nothing else shows them: no last
// heard list, dashboard, admin status or tcd. A message's text is never in the log.
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <array>
#include <atomic>
#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "Callsign.h"
#include "DmrText.h"
#include "PacketStream.h"
#include "PrivateCode.h"
#include "StationTable.h"

class CProtocol;
struct SService;

// Where a call goes; it does not change while the call lasts
struct SPrivateRoute
{
	// as the target's side knows them: DMR IDs for a DMR target, callsigns for an M17 one, for a
	// service as they came in
	SStationId from, to;
	CCallsign fromCs, toCs;		// the caller's callsign and ID; toCs for M17 targets
	std::shared_ptr<CClient> source, target;
	uint8_t sourceSlot = 0, targetSlot = 0;	// 1 or 2, 0 for a client without slots
	CProtocol *protocol = nullptr;	// the target's
	uint64_t pair = 0;		// of the two stations, the same for both directions, never 0
	// a message between two DMR stations: it does not go on burst by burst, it is read and its
	// text sent in the called radio's format
	bool translate = false;
	// to a whole ID of the link's PrivateIds: it may go out on any of the network's timeslots
	bool anySlot = false;
};

// The log lines on a private call or message, all of them begin with who calls whom:
// "Private call MMDVM -> M17 from N0CALL (1234567) to N0CALL-P". Not under m_Mutex, it asks
// the ID database
struct SPrivateLog
{
	std::string what, source;	// "Private call" or "Private message"; the caller's protocol or connection
	SStationId from, to;
	std::string size = "";	// of a message: "24 characters", "position, 5 blocks"
	std::string target = "?";	// the called station's, once it is found
	mutable std::string dropped = "";	// why, once Drop was called

	std::string Begin(void) const;
	void Write(const std::string &end) const;
	std::nullptr_t Drop(const std::string &why) const;	// it goes nowhere
	void SetCharacters(const std::string &utf8);	// size, of a text
};

// A text on its way from one protocol to another (CProtocol::PushText). The target's protocol
// writes its log line and tells the source's how it went
enum class ETextResult { delivered, confirmed, unconfirmed, failed };	// confirmed: by the radio
struct SPrivateText
{
	enum EState { waiting, delivered, dropped };	// delivered: the target's side has it
	std::shared_ptr<const SPrivateRoute> route;
	SPrivateLog log;
	std::string utf8;
	std::shared_ptr<std::atomic<EState>> state = std::make_shared<std::atomic<EState>>(waiting);
	// of a service's text, else empty: called once, from the target's thread, perhaps with the
	// clients locked. reason: of failed and unconfirmed, else empty
	std::function<void(ETextResult, const std::string &reason)> result {};
	std::optional<CTimer> wait {};	// since another call has the timeslot it is to go out on

	void Deliver(const std::string &how, ETextResult r = ETextResult::delivered) const
	{
		log.Write(how);
		*state = delivered;
		if (result)
			result(r, ETextResult::unconfirmed == r ? how : "");
	}
	void Drop(const std::string &why) const
	{
		log.Drop(why);
		*state = dropped;
		if (result)
			result(ETextResult::failed, why);
	}
};

// A text to a talkgroup, for the others on its module (CProtocol::SpreadGroupText)
struct SGroupText
{
	SStationId from;
	char module = ' ';
	std::string utf8;
	SDmrFormat format {};	// of the sender's radio, unknown: it has none
	std::shared_ptr<const CClient> source;	// gets none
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
	// of that transmission, it opens nothing else. dropped: gets the reason
	std::shared_ptr<CPacketStream> Open(std::unique_ptr<CDvHeaderPacket> &, const SStationId &from, const SStationId &to, std::shared_ptr<CClient> source, uint8_t slot, std::string *dropped = nullptr);
	// whether a call would get through now, nothing is taken for it: its route, nullptr when
	// not (logged, the reason is in the log's dropped, "busy" for the target's slot). Call
	// with the clients locked
	std::shared_ptr<const SPrivateRoute> FindCallTarget(SPrivateLog &, const SStationId &from, const SStationId &to, std::shared_ptr<CClient> source, uint8_t slot);
	// from CReflector::CloseStream, after the end of the stream went out; without the clients lock
	void Close(std::shared_ptr<CPacketStream>);
	// of the call with this stream ID on this channel, also for the packets of it still queued
	// when it closed, and when the next call has the channel already; nullptr when its target
	// is gone. Here and below without the ID: the call the channel had last. From any thread
	std::shared_ptr<const SPrivateRoute> GetRoute(char code, uint16_t streamId = 0) const;
	// the target of a message, nullptr: none (logged); no stream. With [Private] Messages on;
	// to another protocol (the route has it) only between two with CarriesTexts, and not without
	// text (false: it is known to have none). The target's timeslot is taken for
	// it with kPrivateData (not an M17 client: its message is a single packet), unless the text
	// waits for it (WaitsForSlot; one from another protocol than DMR also while another call
	// has it). A message that
	// is dropped is not remembered as a conversation. Call with the clients locked. The log
	// gets what is found out about the target, for the caller's line on the delivery.
	// read: between two DMR stations, the text is read already and goes as one (translate)
	std::shared_ptr<const SPrivateRoute> FindMessageTarget(SPrivateLog &, const SStationId &from, const SStationId &to, std::shared_ptr<CClient> source, uint8_t slot, bool text = true, bool read = false);
	// for a text that waits because another call has its timeslot: the route on one that is free now,
	// nullptr: there is none, or it may go nowhere else. Call with the clients locked
	std::shared_ptr<const SPrivateRoute> MoveToFreeSlot(const SPrivateRoute &);
	bool CarriesMessages(void) const { return m_Enabled && m_Messages; }
	// a radio wrote a text in this format, registered (CStationTable); the format for a text to
	// it: the one known, else MessageFormat
	void Wrote(uint32_t dmrid, const SDmrFormat &);
	void Registered(uint32_t dmrid);
	SDmrFormat TextFormatFor(uint32_t dmrid) const;
	// ends this call at its protocol's next CheckStreamsTimeout; how is the end of the log line
	// ("cut: encrypted"), none for one that has ended or is cut already
	void Cut(char code, const std::string &how, uint16_t streamId = 0);
	// the called client's own transmission has its slot: the call goes on without it. Logged once
	void TargetTalks(char code, uint16_t streamId = 0);
	// the client is about to be removed (CClients::RemoveClient calls it): the calls to
	// it end at once, those from it at its protocol's next CheckStreamsTimeout
	void ClientGone(const CClient &);
	// cuts the calls whose caller may not talk any more ([Access], module '-')
	void CheckAccess(void);
	// whether a tcd may connect for this channel: enabled and below [Private] Channels
	bool AcceptsChannel(char code) const { return m_Enabled && IsPrivateCode(code) && PrivateIndex(code) < m_Channels; }
	bool IsStreamIdOpen(uint16_t) const;
	// whether a call runs on this channel, one of these two stations if pair is given; from any
	// thread, false for a code that is none
	bool IsOpen(char code, uint64_t pair = 0) const;

	// a callsign as SStationId has it: with an M17 suffix, without the module
	static std::string StationName(const CCallsign &);
	// [Access]: why the station's call or message goes nowhere, nullptr: it may
	static const char *MayNotTalk(const SStationId &from, const CClient &source);
	// SPrivateRoute::pair of two stations, each its DMR ID or callsign
	static uint64_t PairOf(const std::string &, const std::string &);
	// a client's side in the log: its protocol, a connection to a DMR network by its section
	static std::string SideName(const CClient &);

private:
	struct SChannel
	{
		std::shared_ptr<CPacketStream> stream;	// made once (Enable), never changes after
		std::future<void> router;
		// the rest under m_Mutex
		std::shared_ptr<const SPrivateRoute> route;	// kept until the next call
		uint16_t streamId = 0;
		std::shared_ptr<const SPrivateRoute> before;	// of the call before: packets of it may still be queued
		uint16_t streamIdBefore = 0;
		SStationId from, to;	// as the caller dialled
		bool open = false;
		bool gone = false;	// the target went: nothing goes out any more
		bool talks = false;	// TargetTalks was logged
		std::string log;	// the begin of its log lines
		PrivateClock::time_point opened, closed;
	};

	bool Enable(void);
	void Disable(void);
	void RouterThread(int n);
	void CutChannel(SChannel &, const std::string &how);	// under m_Mutex
	std::shared_ptr<SPrivateRoute> FindRoute(SPrivateLog &, const SStationId &from, const SStationId &to, const std::shared_ptr<CClient> &source, uint8_t slot);
	std::shared_ptr<SPrivateRoute> FindCallRoute(SPrivateLog &, const SStationId &from, const SStationId &to, const std::shared_ptr<CClient> &source, uint8_t slot, ECodecType &sourceCodec, ECodecType &targetCodec, int &channel);
	std::shared_ptr<SPrivateRoute> FindService(SPrivateLog &, const SService &, std::shared_ptr<SPrivateRoute>, const SStationId &to) const;
	static void SetPair(SPrivateRoute &);
	// each of these puts the client and slot it found into the route
	bool FindHeard(const SStationId &from, const SStationId &to, SPrivateRoute &route, bool links) const;
	static bool FindHotspot(const SStationId &to, SPrivateRoute &route);
	static bool FindM17Client(const std::string &name, SPrivateRoute &route);
	bool FindListed(uint32_t dmrid, bool whole, SPrivateRoute &route) const;
	void PickFreeSlot(const SStationId &from, const SStationId &to, SPrivateRoute &route) const;
	bool FindOnLink(const SStationId &from, const SStationId &to, const CCallsign &dialled, SPrivateRoute &route) const;
	std::vector<uint32_t> HeardIdsOf(const CCallsign &, uint32_t client) const;
	bool Translates(const SPrivateRoute &) const;
	int PickStream(bool dmr, bool sameCodec, uint64_t pair) const;
	void Reached(const SPrivateRoute &, const SStationId &from, const SStationId &to, bool ended, int channel);	// under m_Mutex; channel -1: a message

	std::array<SChannel, kMaxPrivate> m_Channel;
	std::atomic<bool> m_Made { false };	// the streams and routers are there
	std::atomic<bool> m_Enabled { false };	// changes to false with the clients locked: no Open runs then
	std::atomic<bool> m_Messages { true };	// [Private] Messages
	std::atomic<bool> m_Translate { true };	// [Private] TranslateMessages
	std::atomic<int> m_Channels { 0 };	// [Private] Channels as they were made
	mutable std::mutex m_Mutex;
	CStationTable m_Table;	// under m_Mutex
	EDmrTextFormat m_MessageFormat = EDmrTextFormat::motorola;	// [Private] MessageFormat, under m_Mutex
	PrivateClock::time_point m_Purged;	// under m_Mutex
};
