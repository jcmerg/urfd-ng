#pragma once

// ServiceProtocol -- texts and calls between the stations and the operator's programs (ServiceHub.h)
//
// Each connected program with the right to text or voice is a client of this protocol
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
//   {"type":"hangup","call":8}  {"type":"reject","call":7}
//   {"type":"call_end","call":7,"reason":"timeout"}               or "hangup", "rejected", "gone"
//
// The audio is in binary messages (ServiceMessage.h), the program's goes out by a clock
// (ServicePacer.h). An "error" on a call has its number: "busy" when the station talks or another
// call has its slot, "too fast", "no audio", "maxtx" and "cut" for a talk of the program that is
// over. A station that talks ends the program's talk, as it does not hear it.
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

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

	// "via" of a station that comes in over this protocol
	static std::string Via(EProtocol);

protected:
	void HandleQueue(void) override;
	void HandleKeepalives(void) override {}
	void DeliverText(const SPrivateText &) override;

private:
	using Client = std::shared_ptr<CServiceClient>;
	struct SCall
	{
		uint32_t number;
		Client client;
		uint64_t pair;		// SPrivateRoute::pair
		SStationId service, station;	// as the program sends to the station
		uint32_t place;		// CClient::GetId of the station's client
		uint16_t in = 0;	// the stream of the station while it talks, on this channel
		char code = 0;
		uint16_t out = 0;	// the program's
		CServicePacer pacer {};
		CServicePacer::Clock::time_point quiet = CServicePacer::Clock::now();	// nobody has talked since
	};
	using Calls = std::map<uint32_t, SCall>;

	bool Run(void);
	// on the hub's thread
	void OnHello(const SService &, uint32_t login);
	void OnGone(const SService &);
	void OnSendText(const SService &, uint32_t login, const nlohmann::json &);
	void OnCall(const SService &, uint32_t login, const nlohmann::json &);
	void OnCallMessage(const SService &, uint32_t login, const nlohmann::json &);	// the others of a call
	void OnAudio(const SService &, uint32_t login, uint32_t call, const int16_t *pcm);
	void Do(std::function<void()>);	// what this protocol's thread is to do, in this order
	// on this protocol's
	void DoAll(void);
	void SendText(const Client &, const nlohmann::json &ref, const SServiceText &);
	void MakeCall(const Client &, const nlohmann::json &ref, const SServiceText &);
	SCall *FindCall(const Client &, uint32_t number);
	void OnStationTalks(char code, uint16_t streamId);
	void StartTalk(SCall &);
	void EndTalk(SCall &);
	void SendAudio(void);
	Calls::iterator EndCall(Calls::iterator, const char *reason);
	void CheckCalls(void);
	void EndCallsOf(const Client &);
	static void Tell(const SCall &, const char *type, const std::string &reason = "");
	int WaitTime(void) const override;

	bool m_Running = false;	// the task
	std::map<std::string, Client> m_Clients;	// by id; changed by the hub's thread with the clients locked
	std::map<std::string, CServiceRate> m_Rates;	// by id, the hub's thread only
	std::mutex m_DoMutex;	// held alone
	std::vector<std::function<void()>> m_Do;	// under m_DoMutex
	// this protocol's thread only
	Calls m_Calls;	// by number
	uint32_t m_LastCall = 0;
	uint8_t m_StreamCounter = 0;
	CServicePacer::Clock::time_point m_Checked;	// CheckCalls
};
