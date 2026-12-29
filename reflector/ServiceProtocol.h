#pragma once

// ServiceProtocol -- texts and calls between the stations and the operator's programs (ServiceHub.h),
// and what the programs send on a module and hear there
//
// Each connected program with the right to one of these is a client of this protocol
// (CServiceClient). g_Private finds it by its numbers and its name before any station
// (CPrivateCalls::FindRoute), from there on it is a target and a source as any other. No socket:
// the hub has the connections, its thread calls the On... handlers here, which leave the work to
// this protocol's task. That runs since there was a service first. The rights to access and
// credentials are g_Access's and g_Credentials's own, they are told here who is connected.
//
//   {"type":"text","to":4711,"from":{"id":1234567,"call":"N0CALL","mode":"DMR","via":"hotspot","auth":"login"},"text":"..."}
//   {"type":"send_text","ref":1,"from":4711,"to":1234567,"text":"..."}
//   {"type":"text_result","ref":1,"result":"failed","reason":"not reachable"}
//
// to and from are a DMR ID or a callsign, of the service a number or its name; id is 0 and call
// empty when they are not known. result: "delivered", "confirmed", "unconfirmed" or "failed"
// (ETextResult), once for each send_text that got no "error". A text's content is never in the log.
//
// A call has a number and lasts over several transmissions, each a private call of its own
// (g_Private) through a transcoder, as PCM on the program's side. Only one side talks at a time:
//
//   {"type":"call_start","call":7,"to":4711,"from":{...}}         a station calls and talks
//   {"type":"talk_end","call":7}  {"type":"talk_start","call":7}  it has ended, talks again; also from the program
//   {"type":"call","ref":2,"from":4711,"to":1234567}              the program calls
//   {"type":"call_state","ref":2,"state":"up","call":8}           or "busy", "unreachable" with a reason and no call
//   {"type":"call_state","call":8,"state":"answered"}             where the station's protocol can tell
//   {"type":"hangup","call":8}  {"type":"reject","call":7}
//   {"type":"call_end","call":7,"reason":"timeout"}               or "hangup", "rejected", "gone"
//
// The audio is in binary messages (ServiceMessage.h), the program's goes out by a clock
// (ServicePacer.h). An "error" on a call has its number: "busy" when the station talks or another
// call has its slot, "too fast", "no audio", "maxtx" and "cut" for a talk of the program that is
// over. A station that talks ends the program's talk, as it does not hear it.
//
// On a module of its Modules a program sends as a station does, with its Callsign and the audio of
// a call. Never while somebody talks there or did less than kModuleQuiet ago, itself included:
//
//   {"type":"module_free","module":"S","free":true}               after the login and when it changes
//   {"type":"announce_start","ref":3,"module":"S"}
//   {"type":"announce_state","ref":3,"module":"S","state":"up","call":9}   or "busy" without a call
//   {"type":"announce_end","call":9}
//   {"type":"announce_state","call":9,"module":"S","state":"ended"}   with a reason unless the program
//                                     ended it: "maxtx", "operator" (StopService), "no audio", "cut"
//                                     "operator" also without one on the air, with "call":0: it may be
//                                     between two pieces
//
// With the right to listen it gets the transmissions of these modules, but its own, from their begin:
//
//   {"type":"module_start","module":"S","stream":10,"from":{"callsign":"N0CALL","mode":"MMDVM"}}
//   {"type":"module_end","module":"S","stream":10}
//
// from is what the dashboard shows and missing where that hides the station (HideUnlisted). The
// audio has the stream's number, which is none of a call.
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

#include "Protocol.h"
#include "ServiceClient.h"
#include "ServicePacer.h"

class CServiceProtocol : public CProtocol
{
public:
	bool Initialize(const char *type, const EProtocol ptype, const uint16_t port, const bool has_ipv4, const bool has_ipv6) override;
	void Reload(void);	// after the hub's
	void Task(void) override;

	bool CarriesPrivate(void) const override { return true; }
	bool CarriesTexts(void) const override { return true; }
	// a place for the call, among as many as Calls allows; its own transmissions are in one already
	bool TakePrivateSlot(CClient &, uint8_t slot, char code, uint64_t pair, bool own) override;
	// the connected service with this number or name
	std::shared_ptr<CClient> FindStation(const SStationId &, uint8_t &slot) override;

	// from the routers, which must not wait. Whether a program listens to the module
	bool Listens(char module) const { return m_Listened & (1u << (module - 'A')); }
	// a transmission of the module begins, or its last packet is out
	void ModuleTalks(char module, bool talks);
	// from a protocol whose radios answer and end a call themselves: the station of the call
	// between the two of pair (SPrivateRoute) has done so. Nothing without a call of a program
	void StationAnswered(uint64_t pair);
	void StationHungUp(uint64_t pair);
	// for the admin socket: ends the calls and announcements of a service
	void StopService(const std::string &id);

	// "via" of a station that comes in over this protocol
	static std::string Via(EProtocol);

protected:
	void HandleQueue(void) override;
	void HandleKeepalives(void) override {}
	void DeliverText(const SPrivateText &) override;

private:
	using Client = std::shared_ptr<CServiceClient>;
	// a transmission of a program
	struct STalk
	{
		uint16_t out = 0;	// its stream, 0 while there is none
		CServicePacer pacer {};
		ECodecType codec = ECodecType::pcm;	// usrp: a recording of FM, tcd takes its noise away
	};
	struct SCall
	{
		uint32_t number;
		Client client;
		uint64_t pair;		// SPrivateRoute::pair
		SStationId service, station;	// as the program sends to the station
		uint32_t place;		// CClient::GetId of the station's client
		uint16_t in = 0;	// the stream of the station while it talks, on this channel
		char code = 0;
		STalk talk {};		// the program's
		CServicePacer::Clock::time_point quiet = CServicePacer::Clock::now();	// nobody has talked since
		bool open = false;	// the program called, the station has not answered
	};
	using Calls = std::map<uint32_t, SCall>;
	struct SAnnouncement
	{
		uint32_t number;
		Client client;
		char module;
		STalk talk {};
	};
	using Announcements = std::map<uint32_t, SAnnouncement>;
	// the transmission of a module on its way to the programs, each with a number of its own
	struct SHeard
	{
		uint16_t streamId;
		std::vector<std::pair<uint32_t, uint32_t>> to;	// login, number
	};

	bool Run(void);
	// on the hub's thread
	void OnHello(const SService &, uint32_t login);
	void OnGone(const SService &);
	void OnSendText(const SService &, uint32_t login, const nlohmann::json &);
	void OnCall(const SService &, uint32_t login, const nlohmann::json &);
	void OnCallMessage(const SService &, uint32_t login, const nlohmann::json &);	// the others of a call
	void OnAnnounce(const SService &, uint32_t login, const nlohmann::json &);
	void OnAudio(const SService &, uint32_t login, uint32_t call, const int16_t *pcm);
	void SetListened(void);
	void Do(std::function<void()>);	// what this protocol's thread is to do, in this order
	// on this protocol's
	void DoAll(void);
	void SendText(const Client &, const nlohmann::json &ref, const SServiceText &);
	void MakeCall(const Client &, const nlohmann::json &ref, const SServiceText &);
	SCall *FindCall(const Client &, uint32_t number);
	void OnStationTalks(char code, uint16_t streamId);
	void StartTalk(SCall &);
	void EndTalk(STalk &);
	const char *SendDue(STalk &);
	void SendAudio(void);
	void StartAnnouncement(const Client &, const nlohmann::json &ref, char module, bool analog);
	Announcements::iterator EndAnnouncement(Announcements::iterator, const std::string &reason);
	void HandleModulePacket(const CPacket &);
	void SetModule(char module, bool talks);
	void CheckModules(void);
	void TellModule(char module, bool free);
	Calls::iterator EndCall(Calls::iterator, const char *reason);
	void CheckCalls(void);
	void EndCallsOf(const Client &);
	static void Tell(const Client &, uint32_t number, const char *type, const std::string &reason = "");
	int WaitTime(void) const override;

	std::atomic<bool> m_Running { false };	// the task
	std::atomic<uint32_t> m_Listened { 0 };	// the modules with a program that listens, a bit each
	std::map<std::string, Client> m_Clients;	// by id; changed by the hub's thread with the clients locked
	std::map<std::string, CServiceRate> m_Rates;	// by id, the hub's thread only
	std::mutex m_DoMutex;	// held alone
	std::vector<std::function<void()>> m_Do;	// under m_DoMutex
	// this protocol's thread only
	Calls m_Calls;	// by number
	Announcements m_Announcements;	// by number, one of a service at a time
	uint32_t m_LastCall = 0;	// for all three, so that a number means one of them
	std::map<char, SHeard> m_Heard;	// by module
	std::map<char, CServicePacer::Clock::time_point> m_Busy;	// until when, max() while somebody talks
	uint8_t m_StreamCounter = 0;
	CServicePacer::Clock::time_point m_Checked;	// CheckCalls
};
