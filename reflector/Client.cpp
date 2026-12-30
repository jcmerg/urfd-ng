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


#include <string.h>
#include "Global.h"
#include "Client.h"
#include "Utils.h"


std::atomic<uint32_t> CClient::s_NextId { 1 };

////////////////////////////////////////////////////////////////////////////////////////
// constructors

CClient::CClient()
{
	m_ReflectorModule = ' ';
	m_ModuleMastered = ' ';
	m_LastKeepaliveTime.start();
	m_ConnectTime = std::time(nullptr);
	m_LastHeardTime = std::time(nullptr);
}

CClient::CClient(const CCallsign &callsign, const CIp &ip, char reflectorModule)
{
	m_ReflectorModule = reflectorModule;
	m_Callsign = callsign;
	m_Ip = ip;
	m_ModuleMastered = ' ';
	m_LastKeepaliveTime.start();
	m_ConnectTime = std::time(nullptr);
	m_LastHeardTime = std::time(nullptr);
}

CClient::CClient(const CClient &client)
{
	m_Callsign = client.m_Callsign;
	m_Ip = client.m_Ip;
	m_ReflectorModule = client.m_ReflectorModule;
	m_ModuleMastered = client.m_ModuleMastered;
	m_LastKeepaliveTime = client.m_LastKeepaliveTime;
	m_ConnectTime = client.m_ConnectTime;
	m_LastHeardTime = client.m_LastHeardTime;
}

////////////////////////////////////////////////////////////////////////////////////////
// status

void CClient::Alive(void)
{
	m_LastKeepaliveTime.start();
}

////////////////////////////////////////////////////////////////////////////////////////
// module

void CClient::SetReflectorModule(char c)
{
	const bool other = (c != m_ReflectorModule);
	m_ReflectorModule = c;
	CheckAccess(other);
}

bool CClient::CheckAccess(bool fresh)
{
	bool login;
	const bool refused = Refuses(m_ReflectorModule, !fresh && !m_Refused, login);
	const bool other = m_Muted.exchange(login) != login;
	return m_Refused.exchange(refused) != refused || other;
}

bool CClient::Refuses(char module, bool linked, bool &login) const
{
	login = false;
	if ( ' ' == module || IsPeer() || IsLink() )
		return false;
	const auto answer = g_Access.MayListen(m_Callsign, GetProtocol(), module, m_Ip, !linked, this);
	login = CAccess::EAnswer::login == answer;
	return CAccess::IsOver(answer) || (CAccess::EAnswer::pending == answer && !linked);
}

bool CClient::IsNewReject(uint16_t sid)
{
	for (const auto id : m_Rejects)
		if (id == sid)
			return false;
	m_Rejects[m_NextReject++ % 4] = sid;
	return true;
}

void CClient::DropStream(uint16_t sid)
{
	if (IsDropped(sid))
		return;
	auto &d = m_Dropped[m_NextDropped++ % 4];
	d.sid = sid;
	d.asked.start();
}

bool CClient::IsDropped(uint16_t sid)
{
	for (auto &d : m_Dropped)
		if (d.sid == sid && d.asked.time() < 1.0)
		{
			d.asked.start();
			return true;
		}
	return false;
}

////////////////////////////////////////////////////////////////////////////////////////
// operators

bool CClient::operator ==(const CClient &client) const
{
	// two connections to one DMR master have the same callsign and address
	return ((client.GetOwnerProtocol() == GetOwnerProtocol()) &&
			(client.m_Callsign == m_Callsign) &&
			(client.m_Ip == m_Ip) &&
			(client.m_ReflectorModule == m_ReflectorModule));
}
