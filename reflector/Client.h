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

#include <atomic>
#include <nlohmann/json.hpp>

#include "Defines.h"
#include "Timer.h"
#include "IP.h"
#include "Callsign.h"
#include "Buffer.h"
#include "Packet.h"

enum class EProtoRev { original, revised, ambe };

class CClient
{
public:
	// constructors
	CClient();
	CClient(const CCallsign &, const CIp &, char = ' ');
	CClient(const CClient &);

	// destructor
	virtual ~CClient() {};

	// operators
	bool operator ==(const CClient &) const;

	// get
	uint32_t GetId(void) const                          { return m_Id; }	// one of its own per client object, for the dashboard
	const CCallsign &GetCallsign(void) const            { return m_Callsign; }
	const CIp &GetIp(void) const                        { return m_Ip; }
	bool HasModule(void) const                          { return m_Callsign.HasModule(); }
	char GetCSModule(void) const                        { return m_Callsign.GetCSModule(); }
	virtual bool HasReflectorModule(void) const          { return GetReflectorModule() != ' '; }
	virtual char GetReflectorModule(void) const         { return m_Refused ? ' ' : m_ReflectorModule; }
	virtual bool IsLinkedTo(char mod) const              { return GetReflectorModule() == mod; }
	std::time_t GetConnectTime(void) const              { return m_ConnectTime; }
	std::time_t GetLastHeardTime(void) const            { return m_LastHeardTime; }

	// set
	void SetCSModule(char c)                             { m_Callsign.SetCSModule(c); }
	void SetReflectorModule(char c);
	char GetSetModule(void) const                        { return m_ReflectorModule; }	// also one it is refused

	// [Access] (g_Access), under the clients lock: a module the client may not listen on is not
	// linked, whatever set it. It is kept, and linked again once the rules allow it.
	// Asks for its modules again, true when what is linked has changed; fresh: also a module that
	// is not known yet is not linked, else it stays as it is
	virtual bool CheckAccess(bool fresh = false);
	bool IsRefused(void) const                           { return m_Refused; }	// it has a module, and none it may listen on
	// only for want of a login (listen=login): it stays, without a module, until that is there. The
	// other refused ones are sent away where the protocol can
	bool IsMuted(void) const                             { return m_Refused && m_Muted; }
	bool IsSentAway(void) const                          { return m_Refused && !m_Muted; }

	// under the clients lock: whether a refused stream of this client is not one of the last
	// ones, for one log line each (a hotspot has two at once, a link more)
	bool IsNewReject(uint16_t sid);
	// under the clients lock: a transmission that began before it was known whether it may
	// (CAccess::EAnswer::pending) goes nowhere until its end, which is a second without a
	// packet that asks: some protocols give the next one the same id
	void DropStream(uint16_t sid);
	bool IsDropped(uint16_t sid);

	// identity
	virtual EProtocol GetProtocol(void) const            { return EProtocol::none; }
	virtual EProtoRev GetProtocolRevision(void) const    { return EProtoRev::ambe; }
	virtual const char *GetProtocolName(void) const      { return "none"; }
	// the protocol instance that made this client, where several of one type run (MMDVMClient)
	virtual const class CProtocol *GetOwnerProtocol(void) const { return nullptr; }
	virtual bool IsNode(void) const                      { return false; }
	virtual bool IsPeer(void) const                      { return false; }
	// a link this reflector keeps to another server, kept as a node but no station of its own
	virtual bool IsLink(void) const                      { return false; }
	virtual bool IsDextraDongle(void) const              { return false; }
	virtual void SetDextraDongle(void)                   { }

	// what stands behind a station's DMR ID, for a service: "login" (this client logged in with that
	// ID and a password of its own), "shared" (with one that others use too, or any) or "none"
	virtual const char *GetAuth(uint32_t /*dmrid*/) const { return "none"; }

	// status
	virtual void Alive(void);
	virtual bool IsAlive(void) const                    { return false; }
	virtual bool IsAMaster(void) const                  { return (m_ModuleMastered != ' '); }
	virtual void SetMasterOfModule(char c)              { m_ModuleMastered = c; }
	virtual void NotAMaster(void)                       { m_ModuleMastered = ' '; }
	char GetModuleMastered(void) const                  { return m_ModuleMastered; }
	virtual void Heard(void)                            { m_LastHeardTime = std::time(nullptr); }
	// the private calls it takes part in (CPrivateCalls), beside a module it may be
	// the master of; as a master it is not removed meanwhile
	void AddPrivateCall(int d)                          { m_PrivateCalls += d; }
	bool InPrivateCall(void) const                      { return m_PrivateCalls > 0; }

private:
	static std::atomic<uint32_t> s_NextId;
	const uint32_t m_Id { s_NextId++ };
	std::atomic<int> m_PrivateCalls { 0 };	// not copied with the client
	uint16_t m_Rejects[4] {};	// stream ids, for IsNewReject
	unsigned m_NextReject = 0;
	struct { uint16_t sid = 0; CTimer asked; } m_Dropped[4];
	unsigned m_NextDropped = 0;

protected:
	// whether the client may not be linked to the module; linked: it is, which an answer not known yet leaves
	bool Refuses(char module, bool linked) const { bool login; return Refuses(module, linked, login); }
	bool Refuses(char module, bool linked, bool &login) const;	// login: only that is missing
	std::atomic<bool> m_Refused { false };	// read by the protocols' threads, too
	std::atomic<bool> m_Muted { false };	// set before it

	// data
	CCallsign   m_Callsign;
	CIp         m_Ip;

	// linked to
	char        m_ReflectorModule;

	// status
	char        m_ModuleMastered;
	CTimer      m_LastKeepaliveTime;
	std::time_t m_ConnectTime;
	std::time_t m_LastHeardTime;
};
