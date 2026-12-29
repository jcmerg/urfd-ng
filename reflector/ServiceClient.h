#pragma once

// ServiceClient -- a program of the operator that is connected (ServiceProtocol.h), as the client
// of the private calls and messages to and from its numbers, and of the modules it sends on and
// listens to
//
// One that listens is linked to all of its modules and the dashboard shows it as any node, the
// others are on no module and no node. One object for each login.
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <set>
#include <string>

#include "Client.h"
#include "ServiceMessage.h"

class CServiceClient : public CClient
{
public:
	CServiceClient(const SService &service, uint32_t login, const CCallsign &callsign)
		// an address of its own: one that still has a call stays for a moment beside the next login's
		: CClient(callsign, CIp(AF_INET, uint16_t(login), "any")), m_Service(service), m_Login(login), m_Label("Service " + service.id) {}

	EProtocol GetProtocol(void) const override       { return EProtocol::service; }
	const char *GetProtocolName(void) const override { return m_Label.c_str(); }
	bool IsAlive(void) const override                { return true; }
	bool IsNode(void) const override                 { return m_Service.listen; }
	bool IsLinkedTo(char mod) const override         { return m_Service.listen && std::string::npos != m_Service.modules.find(mod); }

	const SService &GetService(void) const           { return m_Service; }	// as it was at the login
	uint32_t GetLogin(void) const                    { return m_Login; }	// for g_Services.Send

	// Its calls by the two stations (SPrivateRoute::pair), with the clients locked. A place for
	// one more, true also when that call is there already
	bool TakeCall(uint64_t pair)
	{
		if (m_Calls.count(pair))
			return true;
		if (m_Calls.size() >= m_Service.calls)
			return false;
		return m_Calls.insert(pair).second;
	}
	void KeepCall(uint64_t pair)                     { m_Calls.insert(pair); }	// one that has begun
	void EndCall(uint64_t pair)                      { m_Calls.erase(pair); }
	bool HasCall(uint64_t pair) const                { return m_Calls.count(pair) > 0; }

private:
	const SService m_Service;
	const uint32_t m_Login;
	const std::string m_Label;
	std::set<uint64_t> m_Calls;
};
