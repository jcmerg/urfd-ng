#pragma once

// ServiceProtocol -- texts between the stations and the operator's programs (ServiceHub.h)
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
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

#include "Protocol.h"
#include "ServiceClient.h"

class CServiceProtocol : public CProtocol
{
public:
	bool Initialize(const char *type, const EProtocol ptype, const uint16_t port, const bool has_ipv4, const bool has_ipv6) override;
	void Reload(void);	// after the hub's
	void Task(void) override;

	bool CarriesPrivate(void) const override { return true; }
	bool CarriesTexts(void) const override { return true; }
	// the connected service with this number or name
	std::shared_ptr<CClient> FindStation(const SStationId &, uint8_t &slot) override;

	// "via" of a station that comes in over this protocol
	static std::string Via(EProtocol);

protected:
	void HandleQueue(void) override {}	// it gets no packets
	void HandleKeepalives(void) override {}
	void DeliverText(const SPrivateText &) override;

private:
	struct SOut
	{
		std::shared_ptr<CServiceClient> client;
		nlohmann::json ref;	// null: none
		SServiceText text;
	};

	bool Run(void);
	// on the hub's thread
	void OnHello(const SService &, uint32_t login);
	void OnGone(const SService &);
	void OnSendText(const SService &, uint32_t login, const nlohmann::json &);
	// on this protocol's
	void SendTexts(void);

	bool m_Running = false;	// the task
	std::map<std::string, std::shared_ptr<CServiceClient>> m_Clients;	// by id; changed by the hub's thread with the clients locked
	std::map<std::string, CServiceRate> m_Rates;	// by id, the hub's thread only
	std::mutex m_OutMutex;	// held alone
	std::vector<SOut> m_Out;	// under m_OutMutex
};
