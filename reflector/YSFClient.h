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
#include "Client.h"

class CYsfClient : public CClient
{
public:
	// constructors
	CYsfClient();
	CYsfClient(const CCallsign &, const CIp &, char = ' ');
	CYsfClient(const CYsfClient &);

	// destructor
	virtual ~CYsfClient() {};

	// identity
	EProtocol GetProtocol(void) const           { return EProtocol::ysf; }
	const char *GetProtocolName(void) const     { return "YSF"; }
	bool IsNode(void) const                     { return true; }

	// status
	bool IsAlive(void) const;

	// [YSF] DGIDReturn, under the clients lock: the module the client was on before
	// its first DG-ID switch (' ' none), and the time since its own last transmission
	char GetHomeModule(void) const { return m_HomeModule; }
	void DgidSwitched(char from)   { if (' ' == m_HomeModule) m_HomeModule = from; m_DgidTx.start(); }
	void OwnTx(void)               { m_DgidTx.start(); }
	void ClearHome(void)           { m_HomeModule = ' '; }
	double DgidIdle(void) const    { return m_DgidTx.time(); }

private:
	char   m_HomeModule = ' ';
	CTimer m_DgidTx;
};
