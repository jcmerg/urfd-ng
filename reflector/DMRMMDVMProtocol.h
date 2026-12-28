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

#pragma once

#include <deque>
#include <mutex>
#include <random>
#include <set>
#include <unordered_map>

#include "DMREmbeddedLC.h"
#include "DmrExchange.h"
#include "DmrRelay.h"
#include "Defines.h"
#include "Timer.h"
#include "Protocol.h"
#include "DVHeaderPacket.h"
#include "DVFramePacket.h"
#include "TGModuleMap.h"
#include "PrivateCalls.h"

class CDmrmmdvmClient;

////////////////////////////////////////////////////////////////////////////////////////
// define

// frame type
#define DMRMMDVM_FRAMETYPE_VOICE     0
#define DMRMMDVM_FRAMETYPE_VOICESYNC 1
#define DMRMMDVM_FRAMETYPE_DATASYNC  2

// slot type
#define MMDVM_SLOTTYPE_HEADER        1
#define MMDVM_SLOTTYPE_TERMINATOR    2

// DMRMMDVM Module ID (legacy, used as default CSModule for client callsigns)


// a packet of a text message that is read has ended when no burst came for so long (seconds)
#define DMR_PACKET_PAUSE            0.5
// a radio sends one again that was not confirmed within about 6 s
#define DMR_REPEAT_WAIT             8

// pending auth timeout
#define MMDVM_AUTH_TIMEOUT          30

////////////////////////////////////////////////////////////////////////////////////////
// class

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
};


class CDmrmmdvmProtocol : public CProtocol
{
public:
	// initialization
	bool Initialize(const char *type, const EProtocol ptype, const uint16_t port, const bool has_ipv4, const bool has_ipv6);

	// task
	void Task(void);

	// user management (thread-safe, called from admin socket)
	// saved: false when urfd.ini could not be changed (the change holds until a restart)
	bool AddUser(uint32_t baseId, const std::string &password, bool *saved = nullptr);
	bool AddUserByCallsign(const std::string &callsign, const std::string &password, bool *saved = nullptr);
	// 1 = removed, 0 = not found, -1 = the credential database failed
	int RemoveUser(uint32_t baseId, bool *saved = nullptr);
	int RemoveUserByCallsign(const std::string &callsign, bool *saved = nullptr);
	struct SUserEntry { uint32_t dmrid; std::string callsign; std::string source; };	// source: "ini" or "db"
	std::vector<SUserEntry> GetUsers() const;

	// TG management
	CTGModuleMap &GetTGMap() { return m_TGMap; }
	const CTGModuleMap &GetTGMap() const { return m_TGMap; }

	// peer info
	struct SPeerInfo {
		uint32_t dmrid = 0;
		std::string callsign;
		std::string rxFreq, txFreq;
		std::string txPower, colorCode;
		std::string latitude, longitude;
		std::string height, location, description;
		std::string slots, url, softwareId, packageId;
		bool populated = false;
	};
	// a copy: the admin thread reads it while the protocol thread updates it
	std::unordered_map<std::string, SPeerInfo> GetPeerInfo() const { std::lock_guard<std::mutex> lock(m_PeerInfoMutex); return m_PeerInfoMap; }

	// private calls (Protocol.h)
	bool CarriesPrivate(void) const { return true; }
	bool TakePrivateSlot(CClient &, uint8_t slot, char code, uint64_t pair, bool own);
	std::shared_ptr<CClient> FindStation(const SStationId &, uint8_t &slot);
	bool CarriesTexts(void) const { return true; }
	bool WaitsForSlot(const CClient &, uint8_t slot, uint64_t pair) const;

protected:
	// queue helper
	void HandleQueue(void);
	// a packet of a private call, to its target alone
	void HandlePrivatePacket(const CPacket &);

	// keepalive helpers
	void HandleKeepalives(void);

	// stream helpers
	void OnDvHeaderPacketIn(std::unique_ptr<CDvHeaderPacket> &, const CIp &, uint8_t cmd, uint8_t callType, uint8_t slot, uint32_t sourceTG = 0);

	// packet decoding helpers
	bool IsConnectPacket(const CBuffer &);
	bool IsValidConnectPacket(const CBuffer &, CCallsign *, const CIp &, uint32_t *rawDmrId);
	bool IsValidAuthenticationPacket(const CBuffer &, CCallsign *, const CIp &, uint32_t *rawDmrId);
	bool IsValidDisconnectPacket(const CBuffer &, CCallsign *, uint32_t *rawDmrId);
	bool IsValidConfigPacket(const CBuffer &, CCallsign *, const CIp &);
	bool IsValidOptionPacket(const CBuffer &, CCallsign *, uint32_t *rawDmrId);
	bool IsValidKeepAlivePacket(const CBuffer &, CCallsign *);
	bool IsValidRssiPacket(const CBuffer &, CCallsign *, int *);
	bool IsValidDvHeaderPacket(const CBuffer &, std::unique_ptr<CDvHeaderPacket> &, uint8_t *, uint8_t *, uint8_t *slot);
	static uint16_t DmrdStreamId(const CBuffer &, uint8_t slot);
	static bool IsDmrd(const CBuffer &);
	// the header of a DMRD packet's transmission, from any of its packets
	std::unique_ptr<CDvHeaderPacket> CrackHeader(const CBuffer &, uint16_t sid, char module) const;
	// the three frames of a voice burst; true when they hold nothing but zero bytes
	static bool CrackVoiceBurst(const CBuffer &, uint16_t sid, std::array<std::unique_ptr<CDvFramePacket>, 3> &);
	bool IsValidDvFramePacket(const CIp &, const CBuffer &, std::unique_ptr<CDvHeaderPacket> &, std::array<std::unique_ptr<CDvFramePacket>, 3> &);
	bool IsValidDvLastFramePacket(const CBuffer &, std::unique_ptr<CDvFramePacket> &, uint8_t callType = DMR_GROUP_CALL);

	// private calls: true when the packet is one's and done with
	bool OnPrivatePacketIn(const CBuffer &, const CIp &);
	std::shared_ptr<CPacketStream> OpenPrivateCall(const CBuffer &, const CIp &, uint8_t slot, uint16_t sid);
	SPrivateLog PrivateLog(const char *what, const CBuffer &) const;
	static void DropNotLoggedIn(const SPrivateLog &, const CIp &);
	void NoteLoneBurst(const CBuffer &, const CIp &, uint8_t slot, uint32_t id);
	void CheckLoneBursts(void);
	// a data burst of a private message: relayed to another hotspot, or read for another protocol
	void OnPrivateData(const CBuffer &, const CIp &, uint8_t slot);
	std::shared_ptr<const SPrivateRoute> RelayMessage(const CBuffer &, const std::shared_ptr<CClient> &, uint8_t slot, CBuffer &out);
	struct SMessage;
	std::shared_ptr<const SPrivateRoute> OpenMessage(SMessage &, const CBuffer &);
	void CheckMessages(void);
	void ReadBurst(SMessage &, const SDataBurst &, const CBuffer &);
	void ReadPacket(SMessage &, const CBuffer *);
	// texts between a radio and a station of another protocol
	void DeliverText(const SPrivateText &);
	struct SExchange;
	SExchange *FindExchange(const std::shared_ptr<CClient> &, uint8_t slot, uint32_t radio, uint32_t station);
	SExchange &GetExchange(const std::shared_ptr<CClient> &, uint8_t slot, uint32_t radio, uint32_t station, uint64_t pair);
	void CheckExchanges(void);
	void RunExchange(SExchange &, std::vector<std::pair<CBuffer, CIp>> &out);
	int WaitTime(void) const;
	// where a station is, for the calls to it; with the clients locked
	static void Heard(const CDvHeaderPacket &, CDmrmmdvmClient &, uint8_t slot);

	// calls waiting for their first voice
	void OpenPendingCall(uint16_t streamId);
	bool DropPendingCall(uint16_t streamId, const CIp &, const char *why);
	void CheckPendingCalls(void);
	// drop the dynamic modules whose timeout ran out ([MMDVM] DynamicTimeout)
	void CheckDynamicTimeouts(void);
	// a hotspot's slots changed: client_updated to the WebSocket
	static void NotifyNodeUpdated(const CClient &);
	// a call of this hotspot waits for its first voice on the slot and module
	bool HasPendingCall(const CIp &, uint8_t slot, char module) const;
public:
	// [MMDVM] DynamicTimeout, at start and with a config reload
	static void LoadDynamicTimeout(bool notify = false);
protected:

	// packet encoding helpers
	void EncodeKeepAlivePacket(CBuffer *, std::shared_ptr<CClient>);
	void EncodeAckPacket(CBuffer *, const CCallsign &);
	void EncodeConnectAckPacket(CBuffer *, const CCallsign &, uint32_t);
	void EncodeNackPacket(CBuffer *, const CCallsign &);
	void EncodeClosePacket(CBuffer *, std::shared_ptr<CClient>);
	bool EncodeMMDVMHeaderPacket(const CDvHeaderPacket &, uint8_t, CBuffer *, uint32_t overrideDstId = 0, bool unit = false) const;
	void EncodeMMDVMPacket(const CDvHeaderPacket &, const CDvFramePacket &, const CDvFramePacket &, const CDvFramePacket &, uint8_t, CBuffer *) const;
	void EncodeLastMMDVMPacket(const CDvHeaderPacket &, uint8_t, CBuffer *, uint32_t overrideDstId = 0, bool unit = false) const;
	// an encoded packet for one hotspot: its slot, the TG or station there and its own id
	static void AddressTo(CBuffer &, uint8_t slot, uint32_t dstId, uint32_t rptrId, bool unit = false);
	// a stream's cache with its header, and its voice: true when a burst is complete, in the buffer
	void StartCache(CDmrmmdvmStreamCacheItem &, const CDvHeaderPacket &) const;
	bool EncodeBurst(CDmrmmdvmStreamCacheItem &, const CPacket &, CBuffer *) const;

	// dmr DstId to Module helper
	char DmrDstIdToModule(uint32_t) const;
	// the same for a group call: a TG the server does not map goes to the module
	// a connected MMDVMClient link booked it on (the admin's dynamic TGs)
	char CallTGToModule(uint32_t) const;
	void UpdateLinkTGs(void);
	uint32_t ModuleToDmrDestId(char) const;

	// per-client TG and timeslot lookup for outbound DstId
	uint32_t GetClientTGForModule(const CDmrmmdvmClient *client, char mod, uint8_t slot) const;
	// TG remembered for a slot linked with this TG (XLX private calls 4001-4026 -> TG9)
	uint32_t SlotTGForLink(uint32_t tg, uint8_t callType) const;

	// Buffer & LC helpers
	// unit: unit to unit (a private call), else to a TG
	static std::array<uint8_t, 9> VoiceLC(uint32_t uiSrcId, uint32_t uiDstId, bool unit);
	void AppendVoiceLCToBuffer(CBuffer *, uint32_t uiSrcId, uint32_t uiDstId, bool unit = false) const;
	void AppendTerminatorLCToBuffer(CBuffer *, uint32_t uiSrcId, uint32_t uiDstId, bool unit = false) const;
	void ReplaceEMBInBuffer(CBuffer *, uint8_t, uint8_t lcss = 0) const;
	void AddEmbeddedLC(CDmrmmdvmStreamCacheItem &, uint8_t, CBuffer &) const;
	void TakeSourceTalkerAlias(CDmrmmdvmStreamCacheItem &) const;
	static std::string TalkerAliasText(const CCallsign &);
	void AppendDmrIdToBuffer(CBuffer *, uint32_t) const;
	void AppendDmrRptrIdToBuffer(CBuffer *, uint32_t) const;

	// auth helpers
	static uint32_t ResolveBaseId(uint32_t extId) { return (extId > 9999999) ? extId / 100 : extId; }
	bool VerifyAuthHash(uint32_t rawDmrId, const CIp &Ip, const uint8_t *clientHash);
	static std::string PendingAuthKey(uint32_t rawDmrId, const CIp &Ip);
	void CleanupPendingAuth();

	// INI persistence for user management
	bool IniAddUser(uint32_t baseId, const std::string &password);
	bool IniRemoveUser(uint32_t baseId);

	// RPTC config parsing
	bool ParseConfigPacket(const CBuffer &, const CIp &);
	// RPTO options: static TGs per slot (TS1=26363;TS2=262,2625)
	void ApplyOptions(CDmrmmdvmClient *, const std::string &options);
	// the client's slot a packet of this module goes out on now, taking it for the
	// module; 0: not linked, or the slot carries another call (one call per slot)
	uint8_t TakeSlotFor(CDmrmmdvmClient *, char mod) const;
	// a packet of the hotspot's own open call keeps its slot
	void RefreshOwnCall(const CBuffer &, const CIp &);
	// the module an unmapped TG on this slot goes to
	char SlotActiveModule(const CDmrmmdvmClient *, uint8_t slot) const;

protected:
	// for keep alive
	CTimer         m_LastKeepaliveTime;
	CTimer         m_DynamicCheckTime;
	bool           m_DynamicWaiting = false;	// an expired module waits for a call to end
	CTimer         m_LinkTGsTime;
	std::unordered_map<uint32_t, char> m_LinkTGs;	// TG -> module booked by an MMDVMClient link (UpdateLinkTGs)
	std::set<uint32_t> m_LinkTGsAmbiguous;	// booked on different modules, logged once

	// for stream id
	uint16_t              m_uiStreamId;

	// for queue header caches — keyed by (module, slot)
	struct SCacheKey {
		char module; uint8_t slot;
		bool operator==(const SCacheKey &o) const { return module == o.module && slot == o.slot; }
	};
	struct SCacheKeyHash {
		size_t operator()(const SCacheKey &k) const { return std::hash<char>()(k.module) ^ (std::hash<uint8_t>()(k.slot) << 8); }
	};
	std::unordered_map<SCacheKey, CDmrmmdvmStreamCacheItem, SCacheKeyHash> m_StreamsCache;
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
		uint32_t streamId = 0;	// as it goes out
		uint8_t seq = 0;
		// for a station of another protocol nothing goes out, it is read
		bool read = false;
		uint64_t pair = 0;	// SPrivateRoute::pair
		CDmrDataAssembler data {};
		bool open = false;	// a packet's header came, its end not yet
		bool again = false;	// the radio will send the packet again: why has what was wrong
		enum class EFailed { none, damaged, unknown } failed = EFailed::none;	// a packet that was not read, why has it
		bool quiet = false;	// so far all were responses and the like, which have no log line
	};
	std::vector<SMessage> m_Messages;
	// what goes on between a radio and a station of another protocol, and for a while what was said
	struct SExchange {
		std::shared_ptr<CClient> client;
		uint8_t slot;
		uint32_t radio, station;
		uint64_t pair;
		CDmrExchange x;
		std::deque<SPrivateText> texts {};	// to the radio; the first is with x
		std::shared_ptr<std::atomic<SPrivateText::EState>> handed {};	// the radio's, on its way to the other protocol
		uint32_t streamId = 0;	// of the packet going out
		uint8_t seq = 0;
		// something goes out or is waited for, more than what was said
		bool IsActive(void) const { return x.IsBusy() || handed || !texts.empty(); }
	};
	std::deque<SExchange> m_Exchanges;
	// of the private calls going out, by their code, until their terminator
	std::unordered_map<char, CDmrmmdvmStreamCacheItem> m_PrivateCache;

	// a group call opens its stream with its first voice that is not all zeros:
	// some devices key up on their own after a TG change, three seconds of
	// zero bytes between header and terminator, which is not a call. The slot
	// follows the TG at the header all the same. Keyed by stream id.
	struct SPendingCall {
		std::unique_ptr<CDvHeaderPacket> header;
		CIp ip;
		uint32_t sourceTG = 0;
		CCallsign my, rpt1, rpt2;
		uint8_t slot = DMR_SLOT2;
		CTimer lastPacket;
		uint32_t zeroFrames = 0;
	};
	std::unordered_map<uint16_t, SPendingCall> m_PendingCalls;

	// authentication — per-connection random salt
	struct SPendingAuthEntry {
		uint32_t salt;
		std::chrono::steady_clock::time_point created;
	};
	std::unordered_map<std::string, SPendingAuthEntry> m_PendingAuth;  // "rawDmrId@ip:port" -> salt
	std::mt19937 m_Rng;

	// user passwords — base DMR ID -> password
	mutable std::mutex m_PasswordMutex;
	std::unordered_map<uint32_t, std::string> m_Passwords;

	// TG mapping
	CTGModuleMap m_TGMap;

	// peer info — keyed by IP address string
	mutable std::mutex m_PeerInfoMutex;
	std::unordered_map<std::string, SPeerInfo> m_PeerInfoMap;

	// config data
	unsigned m_DefaultId;
	bool m_RequireAuth = true;
};
