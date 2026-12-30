#pragma once

// DmrPrivate -- the DMR side of private calls and private text messages (PrivateCalls.h)
//
// CDmrPrivateProtocol is the base of a protocol whose clients send and take DMR bursts as
// packets of 55 bytes ("DMRD", as MMDVMHost has them; a protocol with frames of its own converts
// them). It opens the private calls that come in, encodes those that go out, relays messages
// between two DMR stations and reads and writes the texts to and from other protocols and between
// two radios of different formats (SPrivateRoute::translate). It takes what its own stations send to a
// number of [APRS] (Aprs.h): their registration, positions and commands; other texts go on. What a
// protocol does its own way are the hooks below. The bursts of a message to a station of another
// protocol of this class go there with PushData.
//
// The protocol calls, all of it on its own thread and without the clients lock:
// - RefreshOwnCall, then OnPrivatePacketIn, for each DMRD packet that came in, before it looks
//   at it itself
// - HandlePrivatePacket for each packet of its queue whose module is a PrivateCode
// - CheckPrivate once per round of its Task, after CheckStreamsTimeout
// - EndPrivateCalls before it removes a client that is still to get the end of its calls
// - ReceiveDS (or its own wait) with WaitTime(), so that the bursts of a text go out in time
// - Heard for each group transmission it accepted, with the clients locked
//
// Timeslots: each slot (1, 2) of a client has an SSlotOwner, the client's or the protocol's own,
// which SlotOwner returns. A protocol without timeslots, with any number of calls at once,
// returns nullptr there and calls OnPrivatePacketIn with slots = false: its slot is 0 then,
// nothing is ever busy and RefreshOwnCall is not needed. nullptr for a slot that a client with
// timeslots does not have refuses the call.
//
// A protocol with a switch for private calls overrides CarriesPrivate (an atomic, other threads
// ask it too). Off, nothing begins and what runs ends, as with [Private] Enable = false.
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <array>
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AprsStations.h"
#include "DMREmbeddedLC.h"
#include "DmrExchange.h"
#include "DmrLocation.h"
#include "DmrRelay.h"
#include "Defines.h"
#include "Timer.h"
#include "Protocol.h"
#include "DVHeaderPacket.h"
#include "DVFramePacket.h"
#include "MessageState.h"
#include "PrivateCalls.h"
#include "SlotOwner.h"

////////////////////////////////////////////////////////////////////////////////////////
// define

// frame type
#define DMRMMDVM_FRAMETYPE_VOICE     0
#define DMRMMDVM_FRAMETYPE_VOICESYNC 1
#define DMRMMDVM_FRAMETYPE_DATASYNC  2

// slot type
#define MMDVM_SLOTTYPE_HEADER        1
#define MMDVM_SLOTTYPE_TERMINATOR    2

// a packet of a text message that is read has ended when no burst came for so long (seconds)
#define DMR_PACKET_PAUSE            0.5
// a radio sends one again that was not confirmed within about 6 s
#define DMR_REPEAT_WAIT             8
// how long a text to a talkgroup waits for a free timeslot (seconds)
#define DMR_GROUP_TEXT_WAIT         60
// and one from another protocol to a radio
#define DMR_TEXT_WAIT               60

////////////////////////////////////////////////////////////////////////////////////////
// class

// A burst of a private message on its way to the called station's protocol
struct SPrivateData
{
	std::shared_ptr<const SPrivateRoute> route;	// of its message, one object for all its bursts
	uint8_t dataType = 0;	// DMR_DT_*
	std::array<uint8_t, 33> burst {};	// as it came in
	std::shared_ptr<SMessageState> state;	// what the called side says of it, one object as well
};

class CDmrmmdvmStreamCacheItem
{
public:
	CDvHeaderPacket m_dvHeader;
	CDvFramePacket  m_dvFrame0;
	CDvFramePacket  m_dvFrame1;

	uint8_t  m_uiSeqId;
	bool     m_bDropped = false;	// no DMR ID for the stream, nothing of it goes out

	// talker alias of the stream, one of its LCs per superframe
	std::vector<std::array<uint8_t, 9>> m_TalkerAlias;
	unsigned        m_uiSuperframe = 0;
	unsigned        m_uiTAIndex = 0;	// next of its LCs to send
	bool            m_bEmbeddedReady = false;
	CDmrEmbeddedLC  m_Embedded;
	// a talker alias the DMR source sends (BrandMeister, the radio) replaces
	// ours, its text in our format
	CDmrTalkerAliasIn m_SourceTA;
	// a private call: its voice LC, sent in turn with the talker alias
	bool m_bPrivate = false;
	std::array<uint8_t, 9> m_VoiceLC {};
	uint32_t m_uiWireId = 0;	// a private call: PrivateStreamId
};

class CDmrPrivateProtocol : public CProtocol
{
public:
	// private calls (Protocol.h)
	bool CarriesPrivate(void) const override { return true; }
	bool TakePrivateSlot(CClient &, uint8_t slot, char code, uint64_t pair, bool own) override;
	bool IsPrivateSlotFree(CClient &, uint8_t slot, uint64_t pair) const override;
	bool CarriesTexts(void) const override { return true; }
	bool WaitsForSlot(const CClient &, uint8_t slot, uint64_t pair) const override;
	// a burst for a client of this protocol, from the thread of the caller's; false: too many wait
	// already, nothing is logged. Without the clients lock
	bool PushData(const SPrivateData &);

protected:
	////////////////////////////////////////////////////////////////////////////////////////
	// hooks, what differs per protocol

	// The slot's owner, nullptr: the client has no slots. With the clients locked, also from
	// the thread of another protocol (TakePrivateSlot, WaitsForSlot): what it returns is only
	// touched under that lock
	virtual SSlotOwner *SlotOwner(CClient &, uint8_t slot) const = 0;
	// Sends a packet to a client: ID, slot and flags of the called station are in it, the
	// repeater ID (SetRepeaterId) is the protocol's to set. On its own thread, without the clients lock
	virtual void SendPrivate(CBuffer &dmrd, CClient &) = 0;
	// The protocol in the log, a connection by its name. On its own thread, with or without the clients lock: a constant
	virtual std::string LogName(void) const = 0;	// the same as its clients' GetProtocolName()
	// The client a packet from this address is of, nullptr: none is logged in; by default the one
	// of this protocol there. On its own thread, with the clients locked
	virtual std::shared_ptr<CClient> ClientAt(const CIp &) const;
	// Whether a private call to this ID is none but a command, which links or unlinks a module:
	// OnPrivatePacketIn leaves it to the caller. On its own thread, without the clients lock
	virtual bool IsCommand(uint32_t dst) const = 0;
	// A transmission of the client was accepted, group or private: tells g_Private where its
	// station is. On its own thread, with the clients locked
	virtual void Heard(const CDvHeaderPacket &, CClient &, uint8_t slot);
	// A call or message begins to go out: its stream ID in the packets, by default the one urfd has
	// for it. source: the client it comes from, nullptr for a text that urfd wrote itself. On its own
	// thread, with or without the clients lock
	virtual uint32_t PrivateStreamId(const CClient * /*source*/, uint32_t streamId) { return streamId; }
	// Whether a message goes out with all its preambles. false: with the first of several in a row,
	// MMDVMHost makes 15 of each. A constant, from any thread
	virtual bool TakesAllPreambles(void) const { return false; }
	// Whether bursts of the message that went out with this stream ID (PrivateStreamId) through
	// SendPrivate still wait to be sent: its log line waits with them. A protocol that drops what waits
	// calls CutPrivateCall. false: they all go at once. On its own thread, without the clients lock
	virtual bool IsMessageWaiting(uint32_t /*wireId*/) const { return false; }
	// Whether a text that waits for the radio's answer keeps the timeslot until its last try.
	// false: only for the hang time, then a group call may take it; the text is dropped if that has
	// the slot when the next try is due. A constant, on its own thread
	virtual bool KeepsSlotForAnswer(void) const { return false; }
	// With TakesGroupTexts. The module a client's text to this TG goes to, ' ': none
	virtual char GroupTextModule(const CClient &, uint8_t /*slot*/, uint32_t /*tg*/) const { return ' '; }
	// The TG and slot on which a client gets those of the module, 0: it does not. Both on the
	// protocol's thread, with the clients locked
	virtual uint32_t GroupTextTG(const CClient &, char /*module*/, uint8_t & /*slot*/) const { return 0; }

	////////////////////////////////////////////////////////////////////////////////////////
	// for the protocol's task

	// private calls: true when the packet is one's and done with. slots: false for a protocol
	// without timeslots
	bool OnPrivatePacketIn(const CBuffer &, const CIp &, bool slots = true);
	// a packet of the client's own open call keeps its slot
	void RefreshOwnCall(const CBuffer &, const CIp &);
	// a packet of a private call, to its target alone
	void HandlePrivatePacket(const CPacket &);
	// what ended or is due of the calls, messages and texts
	void CheckPrivate(void);
	// ends the private calls from and to a client: those going out get their terminators now, what
	// is still queued of them goes nowhere. So do the messages coming in from it. why: for their
	// log lines. Without the clients lock
	void EndPrivateCalls(const CClient &, const std::string &why);
	// ends the call or message that goes out with this stream ID (PrivateStreamId), nothing for one
	// that is over. why: a string literal
	void CutPrivateCall(uint32_t wireId, const char *why);
	// after OnPrivatePacketIn: whether the packet is of a message that goes nowhere
	bool IsMessageRefused(const CBuffer &, const CClient &, uint8_t slot) const;
	bool IsPrivateOn(void) const;	// [Private] and the protocol's own switch
	// a log line on a private packet: its two stations
	SPrivateLog PrivateLog(const char *what, const CBuffer &) const;
	int WaitTime(void) const override;

	////////////////////////////////////////////////////////////////////////////////////////
	// packets, for group calls as well. Not virtual: this class uses these also when the
	// protocol has helpers of the same names

	static uint32_t ResolveBaseId(uint32_t extId) { return (extId > 9999999) ? extId / 100 : extId; }

	// packet decoding helpers
	static uint16_t DmrdStreamId(const CBuffer &, uint8_t slot);
	static bool IsDmrd(const CBuffer &);
	// the sync of a packet's burst (7 bytes); true when it is one of data
	static bool IsDataSync(const CBuffer &, uint8_t *dmrsync);
	// the header of a DMRD packet's transmission, from any of its packets
	std::unique_ptr<CDvHeaderPacket> CrackHeader(const CBuffer &, uint16_t sid, char module) const;
	// the three frames of a voice burst; true when they hold nothing but zero bytes
	static bool CrackVoiceBurst(const CBuffer &, uint16_t sid, std::array<std::unique_ptr<CDvFramePacket>, 3> &);
	// sid: of the stream it ends, 0: DmrdStreamId with the slot in the packet
	static bool IsValidDvLastFramePacket(const CBuffer &, std::unique_ptr<CDvFramePacket> &, uint8_t callType = DMR_GROUP_CALL, uint16_t sid = 0);

	// packet encoding helpers. What they encode goes through AddressTo for each client. fallbackId:
	// the source of a caller without a DMR ID; none (0) for a private call, which always has one
	static bool EncodeMMDVMHeaderPacket(const CDvHeaderPacket &, uint8_t, CBuffer *, uint32_t uiDstId, uint32_t fallbackId, bool unit = false);
	static void EncodeMMDVMPacket(const CDvHeaderPacket &, const CDvFramePacket &, const CDvFramePacket &, const CDvFramePacket &, uint8_t, CBuffer *, uint32_t fallbackId);
	static void EncodeLastMMDVMPacket(const CDvHeaderPacket &, uint8_t, CBuffer *, uint32_t uiDstId, uint32_t fallbackId, bool unit = false);
	// an encoded packet for one hotspot: its slot, the TG or station there and its own id
	static void AddressTo(CBuffer &, uint8_t slot, uint32_t dstId, uint32_t rptrId, bool unit = false);
	static void SetRepeaterId(CBuffer &, uint32_t rptrId);
	// a stream's cache with its header, and its voice: true when a burst is complete, in the buffer
	static void StartCache(CDmrmmdvmStreamCacheItem &, const CDvHeaderPacket &);
	static bool EncodeBurst(CDmrmmdvmStreamCacheItem &, const CPacket &, CBuffer *, uint32_t fallbackId);

	// Buffer & LC helpers
	// unit: unit to unit (a private call), else to a TG
	static std::array<uint8_t, 9> VoiceLC(uint32_t uiSrcId, uint32_t uiDstId, bool unit);
	static void AppendVoiceLCToBuffer(CBuffer *, uint32_t uiSrcId, uint32_t uiDstId, bool unit = false);
	static void AppendTerminatorLCToBuffer(CBuffer *, uint32_t uiSrcId, uint32_t uiDstId, bool unit = false);
	static void ReplaceEMBInBuffer(CBuffer *, uint8_t, uint8_t lcss = 0);
	static void AddEmbeddedLC(CDmrmmdvmStreamCacheItem &, uint8_t, CBuffer &);
	static void TakeSourceTalkerAlias(CDmrmmdvmStreamCacheItem &);
	static std::string TalkerAliasText(const CCallsign &);
	static void AppendDmrIdToBuffer(CBuffer *, uint32_t);
	static void AppendDmrRptrIdToBuffer(CBuffer *, uint32_t);

	std::mt19937 m_Rng { std::random_device{}() };	// for the protocol's thread

private:
	bool AreMessagesOn(void) const;
	void SendTerminator(CDmrmmdvmStreamCacheItem &, const SPrivateRoute &);
	std::shared_ptr<CPacketStream> OpenPrivateCall(const CBuffer &, const CIp &, uint8_t slot, uint16_t sid);
	void DropNotLoggedIn(const SPrivateLog &, const CIp &) const;
	void NoteLoneBurst(const CBuffer &, const CIp &, uint8_t slot, uint32_t id);
	void CheckLoneBursts(void);
	// a data burst of a private message: relayed to another DMR station, or read
	void OnPrivateData(const CBuffer &, const CIp &, uint8_t slot);
	bool RelayMessage(const CBuffer &, const std::shared_ptr<CClient> &, uint8_t slot, SPrivateData &out);
	void GiveData(const SPrivateData &);
	struct SMessage;
	struct SExchange;
	struct SHeldBurst;
	bool AdmitMessage(SMessage &, const CBuffer &);
	std::shared_ptr<const SPrivateRoute> OpenMessage(SMessage &, const CBuffer &, bool read = false);
	const char *WhyNotOn(const SMessage &) const;
	bool PassBurst(SMessage &, const SHeldBurst &, SPrivateData &out);
	void PassHeld(SMessage &, std::vector<SHeldBurst> held);
	void SendPassed(SMessage &);
	bool IsBehind(const SMessage &) const;
	static void NoteFormat(const SMessage &);
	static void Learn(SMessage &, const SHeldBurst &);
	static bool IsListening(const SExchange *);
	static void CutMessage(SMessage &, const std::string &why);
	void CheckMessages(void);
	// and its way out: the bursts of PushData on this protocol's thread
	void HandleData(void);
	void SendData(const SPrivateData &);
	static CBuffer DataPacket(uint32_t src, uint32_t dst, uint8_t slot, uint32_t streamId, uint8_t seq, uint8_t dataType, const uint8_t *burst, bool unit = true);
	void ReadBurst(SMessage &, const SDataBurst &, const CBuffer &);
	void ReadPacket(SMessage &, const CBuffer *);
	// positions to a number of [APRS]
	bool OpenAprs(SMessage &, const CBuffer &);
	void ReadAprs(SMessage &, const CBuffer &, SExchange &, EDmrGot got, std::vector<SHeldBurst> held);
	void TakeLocation(SMessage &, SExchange &, const SDmrDatagram &);
	bool PassAprs(SMessage &, const CBuffer &, std::vector<SHeldBurst> held);
	void AnswerAprs(const SMessage &, SExchange &, const std::string &utf8);
	struct SAprsRadio;
	SAprsRadio *FindAprsRadio(const SExchange &);
	SAprsRadio &AprsRadio(const SExchange &);
	void DropLocation(SExchange &);
	void CheckAprs(void);
	// texts between a radio and a station of another protocol
	void DeliverText(const SPrivateText &) override;
	SExchange *FindExchange(const std::shared_ptr<CClient> &, uint8_t slot, uint32_t radio, uint32_t station);
	SExchange &GetExchange(const std::shared_ptr<CClient> &, uint8_t slot, uint32_t radio, uint32_t station, uint64_t pair);
	void CheckExchanges(void);
	// texts to a talkgroup
	void OnGroupData(const CBuffer &, const CIp &, uint8_t slot);
	void DeliverGroupText(const SGroupText &) override;
	void CheckGroupTexts(void);
	void EndText(SExchange &, DmrClock::time_point now);
	void RunExchange(SExchange &, std::vector<std::pair<CBuffer, std::shared_ptr<CClient>>> &out);

	// private calls of which only burst A came so far, by the stream id as it is on the wire
	struct SLoneBurst {
		CIp ip;
		uint8_t slot;
		uint32_t id;
		CTimer time;	// since the last one
		SPrivateLog log;
	};
	std::vector<SLoneBurst> m_LoneBursts;
	// the text messages coming in, until STREAM_TIMEOUT after their last burst. By client, slot
	// and the two stations: every packet may have a stream id of its own
	struct SHeldBurst {
		SDataBurst info;
		uint8_t dataType;
		std::array<uint8_t, 33> burst;
	};
	struct SMessage {
		std::shared_ptr<CClient> source;
		uint8_t slot;
		uint32_t src, dst;
		SPrivateLog log;
		CTimer time {};		// since the last burst
		std::shared_ptr<const SPrivateRoute> route {};	// from its first burst that was carried
		bool over = false;	// dropped and logged, the rest goes nowhere
		std::string why {};	// of the first burst that was not carried
		uint8_t seen = 0;	// of its packet, also when nothing goes out: 1 a header, 2 a block
		bool preamble = false;	// the last burst that went out was one
		bool secondFollows = false;	// its header announced a second one, which has not come
		bool header = false;	// one went out
		bool response = false;	// they are all of responses
		unsigned blocks = 0;	// that went out after it
		std::string kind {};	// DmrKind of its last whole packet, for its line at the end
		std::shared_ptr<SMessageState> state {};	// SPrivateData::state
		// for a station that is not on DMR, or whose radio has another format, nothing goes out,
		// it is read
		bool read = false;
		bool hold = false;	// read, but its bursts go on as they came when it is not to be translated
		std::vector<SHeldBurst> held {};	// of the packet that is read
		std::deque<SPrivateData> passed {};	// they go on, one each kDmrBurstTime
		DmrClock::time_point nextPassed {};
		bool wasHeld = false;	// that is what happened
		bool ended = false;	// the next message of the two has begun, only passed still goes out
		bool heard = false;	// the station may transmit
		uint64_t pair = 0;	// SPrivateRoute::pair
		CDmrDataAssembler data {};	// also of one that goes on as it is, for its kind
		bool open = false;	// a packet's header came, its end not yet
		bool handed = false;	// over, as its text went to the other protocol
		bool again = false;	// the radio will send the packet again: why has what was wrong
		enum class EFailed { none, damaged, unknown } failed = EFailed::none;	// a packet that was not read, why has it
		bool quiet = false;	// so far all were responses and the like, which have no log line
		bool aprs = false;	// to a number of [APRS]
	};
	std::vector<SMessage> m_Messages;
	// those that are over here while the called side still has bursts of them to send
	struct SMessageEnd {
		SPrivateLog log;
		std::shared_ptr<SMessageState> state;
	};
	std::vector<SMessageEnd> m_MessageEnds;
	// the messages going out, until some time after their last burst
	struct SMessageOut {
		std::shared_ptr<const SPrivateRoute> route;
		std::shared_ptr<SMessageState> state;
		uint32_t streamId;
		uint8_t seq = 0;
		CTimer time {};
	};
	std::vector<SMessageOut> m_MessagesOut;
	static constexpr size_t kMaxData = 256;	// some whole messages
	std::mutex m_DataMutex;	// held alone
	std::deque<SPrivateData> m_Data;	// PushData, under m_DataMutex
	// what goes on between a radio and a station of another protocol, and for a while what was said
	struct SExchange {
		std::shared_ptr<CClient> client;
		uint8_t slot;
		uint32_t radio, station;
		uint64_t pair;
		CDmrExchange x;
		std::string side {};	// the station's, for the log
		bool dmr = false;	// the station has a radio as well
		std::deque<SPrivateText> texts {};	// to the radio; the first is with x, once it has the slot
		std::shared_ptr<std::atomic<SPrivateText::EState>> handed {};	// the radio's, on its way to the other protocol
		uint32_t streamId = 0;	// of the packet going out
		uint8_t seq = 0;
		std::string answer {};	// to its last command, of an SAprsRadio's station
		bool location = false;	// what x has is no text but urfd's of an SAprsRadio
		// something goes out or is waited for, more than what was said
		bool IsActive(void) const { return x.IsBusy() || handed || location || !texts.empty(); }
		// the first text may wait for the slot when another call has it, before its first try, and
		// where the slot is not kept (KeepsSlotForAnswer) before the others: it is from another
		// protocol. A radio repeats its own, and those of [APRS] come when the slot is free
		bool MayWait(bool kept) const { return !dmr && !texts.empty() && texts.front().route && (!x.IsBusy() || (!kept && x.IsDue())); }
	};
	std::deque<SExchange> m_Exchanges;
	// the texts to a talkgroup coming in, until STREAM_TIMEOUT after their last burst
	struct SGroupIn {
		std::shared_ptr<CClient> client;
		uint8_t slot;
		uint32_t src, tg;
		SPrivateLog log;
		CDmrDataAssembler data { true };
		CTimer time {};
	};
	std::vector<SGroupIn> m_GroupsIn;
	// and those going out, one for each client: it waits for the slot, then a burst each kDmrBurstTime
	struct SGroupOut {
		std::shared_ptr<CClient> client;
		uint8_t slot;
		uint32_t src, tg;
		uint64_t pair;
		uint32_t streamId;
		std::vector<SDmrBurst> bursts;
		size_t next = 0;
		DmrClock::time_point due {};
		CTimer time {};
	};
	std::deque<SGroupOut> m_GroupsOut;
	uint16_t m_GroupNumber = 0;
	// the radios that registered with a number of [APRS] or report to it as they were asked to
	struct SAprsRadio {
		std::shared_ptr<CClient> client;
		uint8_t slot;
		uint32_t radio, station;
		uint64_t pair;
		CAprsRadio x {};
		size_t last = 0;	// the hash of what it said, most of it comes twice; never the position itself
		DmrClock::time_point lastTime {};
		bool noPlace = false;	// it said so, once in the log
	};
	static void LogAprs(const SAprsRadio &, const std::string &what);	// never a position
	std::vector<SAprsRadio> m_AprsRadios;
	DmrClock::time_point m_NextAprs {};
	// of the private calls going out, by their code, until their terminator
	std::unordered_map<char, CDmrmmdvmStreamCacheItem> m_PrivateCache;
};
