#pragma once

// ServiceClient -- a program of the operator that is connected (ServiceProtocol.h), as the client
// of the private calls and messages to and from its numbers
//
// It is on no module, and no node for the dashboard. One object for each login.
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <atomic>
#include <string>

#include "Client.h"
#include "ServiceMessage.h"

class CServiceClient : public CClient
{
public:
	CServiceClient(const SService &service, const CCallsign &callsign)
		: CClient(callsign, CIp(AF_INET, 0, "any")), m_Service(service), m_Label("Service " + service.id) {}

	EProtocol GetProtocol(void) const override       { return EProtocol::service; }
	const char *GetProtocolName(void) const override { return m_Label.c_str(); }
	bool IsAlive(void) const override                { return true; }

	const SService &GetService(void) const           { return m_Service; }	// as it was at the login

	// the connection has ended: nothing of this login goes to the program any more, another one
	// may be connected by then
	void SetGone(void)                               { m_Gone = true; }
	bool IsGone(void) const                          { return m_Gone; }

private:
	const SService m_Service;
	const std::string m_Label;
	std::atomic<bool> m_Gone { false };
};
