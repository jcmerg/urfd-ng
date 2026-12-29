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

#include "Defines.h"
#include "Timer.h"
#include "Protocol.h"
#include "DVHeaderPacket.h"
#include "DVFramePacket.h"
#include "M17CRC.h"
#include "PrivateCalls.h"

#include <regex>

////////////////////////////////////////////////////////////////////////////////////////
// define

// the type of a packet with a text message
#define M17_PACKET_SMS 0x05U

////////////////////////////////////////////////////////////////////////////////////////
// class

class CM17StreamCacheItem
{
public:
	CM17StreamCacheItem() : m_iSeqCounter(0) {}

	CDvHeaderPacket m_dvHeader;
	uint32_t        m_iSeqCounter;
	bool            m_bNotForPeers = false; // from an interlinked mrefd, or not for other reflectors
};

class CM17Protocol : public CProtocol
{
public:
	// initialization
	bool Initialize(const char *type, const EProtocol ptype, const uint16_t port, const bool has_ipv4, const bool has_ipv6);

	// task
	void Task(void);

	// private calls (Protocol.h)
	bool CarriesPrivate(void) const { return true; }
	bool TakePrivateSlot(CClient &, uint8_t slot, char code, uint64_t pair, bool own);
	bool IsPrivateSlotFree(CClient &, uint8_t slot, uint64_t pair) const;
	bool CarriesTexts(void) const { return true; }

protected:
	// queue helper
	void HandleQueue(void);
	// a packet of a private call, to its target alone
	void HandlePrivatePacket(const CPacket &);

	// keepalive helpers
	void HandleKeepalives(void);

	// mrefd interlink helpers, PEER_DROP marks peer data for no shared module
	static constexpr char PEER_DROP = '!';
	static std::string Designator(const CCallsign &);
	void HandlePeerLinks(void);
	char StripPeerModule(CBuffer &, const CIp &);
	void OnInterlinkConnectIn(const CCallsign &, const char *, const CIp &);
	void OnInterlinkAckIn(const CCallsign &, const char *, const CIp &);
	bool RemovePeer(const CIp &);
	bool IsPeer(const CIp &);
	bool IsPeerMastering(char);
	bool IsInterlinkListed(const CCallsign &, const CIp &, const char *, bool &) const;
	CBuffer PeerPacket(const SM17Frame &, const CClient &, char);

	// stream helpers
	void OnDvHeaderPacketIn(std::unique_ptr<CDvHeaderPacket> &, const CIp &, char peerModule = ' ');
	void OnVoiceFrameIn(std::unique_ptr<CDvFramePacket> &, const CIp &);
	// a frame of the client's own call on this module or PrivateCode
	static void HoldSlot(const CIp &, char mod, bool last);

	// private calls: true when the frame is one's and done with
	bool OnPrivateFrameIn(const CBuffer &, const CIp &, std::unique_ptr<CDvHeaderPacket> &, std::unique_ptr<CDvFramePacket> &);
	std::shared_ptr<CPacketStream> OpenPrivateCall(std::unique_ptr<CDvHeaderPacket> &, const CIp &, const std::string &to, const SPrivateLog &);
	// whether a destination address is a station's callsign, and that as SStationId has it
	// (empty: one no station can be found under)
	bool PrivateDestination(const uint8_t *addr, std::string &callsign) const;
	bool IsPrivateTo(const uint8_t *dst) const;
	static SPrivateLog PrivateLog(const char *what, const uint8_t *src, const uint8_t *dst);
	static void DropNotLinked(const SPrivateLog &, const CIp &);
	void LogRefusedFrame(const CBuffer &, const CIp &);
	static std::string SmsText(const CBuffer &);
	void DeliverText(const SPrivateText &);
	void OnPrivateMessage(const CBuffer &, const CIp &, const CCallsign &src, const std::shared_ptr<CClient> &sender);

	// client helpers
	bool IsListenOnlyClient(const CIp &);

	// position helpers
	// interlink: the stream came from a peer M17 reflector
	void OnGnssIn(const CCallsign &, char module, bool interlink, const uint8_t *);

	// echo helpers
	bool IsEchoPlaybackFor(const CClient &, char) const;

	// packet mode helpers
	void OnPacketModePacketIn(const CBuffer &, const CIp &, char peerModule = ' ');
	void LogDamagedPacket(CBuffer &, const CIp &);

	// the callsign checks of mrefd, on the raw M17 address
	static std::string M17Address(const uint8_t *);
	static std::string LogAddress(const uint8_t *);
	bool IsM17ClientCallsign(const uint8_t *) const;
	bool IsValidWithSuffix(CCallsign callsign) const;
	static bool IsParrotAddress(const uint8_t *);

	// packet decoding helpers
	bool IsValidConnectPacket(const CBuffer &, CCallsign &, char &);
	bool IsValidListenPacket(const CBuffer &, CCallsign &, char &);
	bool IsValidDisconnectPacket(const CBuffer &, CCallsign &);
	bool IsValidKeepAlivePacket(const CBuffer &, CCallsign &);
	bool IsValidDvPacket(const CBuffer &, const CIp &, char, std::unique_ptr<CDvHeaderPacket> &, std::unique_ptr<CDvFramePacket> &);
	bool IsValidPacketModePacket(const CBuffer &) const;
	bool IsValidInterlinkPacket(const CBuffer &, const char *, CCallsign &, char *) const;

	// packet encoding helpers
	void EncodeKeepAlivePacket(CBuffer &);
	void EncodeInterlinkPacket(CBuffer &, const char *tag, const char *modules) const;
	void EncodeInterlinkShortPacket(CBuffer &, const char *) const;
	void EncodeM17Packet(SM17Frame &, const CDvHeaderPacket &, const CDvFramePacket *, uint32_t) const;

protected:
	// for keep alive
	CTimer m_LastKeepaliveTime;

	// mrefd interlinks
	CTimer    m_LastPeersLinkTime;
	CCallsign m_InterlinkCallsign;
	bool      m_bInterlink = false;

	// for queue header caches
	std::unordered_map<char, CM17StreamCacheItem> m_StreamsCache;

private:
	CM17CRC m17crc;

	// as mrefd: a client (also a data source) and the more permissive listen-only callsign
	const std::regex m_ClientRegEx { "^([0-9]?[A-Z]{1,2}[0-9]{0,2}/)?[0-9]?[A-Z]{1,2}[0-9]{1,2}[A-Z]{1,4}([ -/\\.][A-Z0-9 -/\\.]*)?$", std::regex::extended };
	const std::regex m_ListenRegEx { "^[0-9]?[A-Z][A-Z0-9]{2,8}$", std::regex::extended };
	// a destination that names a station: with a digit, also one that may not link (DL100ABC),
	// with a prefix, suffix or module; and the reflectors that look like one
	const std::regex m_StationRegEx { "^([0-9]?[A-Z]{1,2}[0-9]{0,2}/)?[0-9]?[A-Z]+[0-9][A-Z0-9]*([ -/\\.].*)?$", std::regex::extended };
	const std::regex m_ReflectorRegEx { "^(M17([ -].*)?|(URF|XLX|XRF|DCS|REF)[A-Z0-9]{3}[ -]*[A-Z]?)$", std::regex::extended };
};
