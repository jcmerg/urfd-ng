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

class CDplusClient : public CClient
{
public:
	// constructors
	CDplusClient();
	CDplusClient(const CCallsign &, const CIp &, char = ' ');
	CDplusClient(const CDplusClient &);

	// destructor
	virtual ~CDplusClient() {};

	// identity
	EProtocol GetProtocol(void) const override  { return EProtocol::dplus; }
	const char *GetProtocolName(void) const override { return "DPlus"; }
	bool IsNode(void) const override            { return true; }
	bool IsDextraDongle(void) const override    { return m_bDextraDongle; }
	void SetDextraDongle(void) override         { m_bDextraDongle = true; }

	// status
	bool IsAlive(void) const override;
	void SetMasterOfModule(char) override;

	// it gets every module's streams, but those of the ones it may not listen on ([Access]);
	// its module is the one it talked on last
	bool CheckAccess(bool fresh = false) override;
	char GetReflectorModule(void) const override { const char m = CClient::GetReflectorModule(); return Hears(m) ? m : ' '; }
	bool Hears(char module) const               { return m_RefusedModules.npos == m_RefusedModules.find(module); }

protected:
	// data
	bool m_bDextraDongle;
	std::string m_RefusedModules;
};
