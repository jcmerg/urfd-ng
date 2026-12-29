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
#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <sstream>

#include "ListFile.h"
#include "Global.h"
#include "RejectLog.h"
#include "DMRMMDVMClient.h"
#include "DMRMMDVMProtocol.h"
#include "MMDVMClientProtocol.h"
#include "Notifier.h"
#include "SHA256.h"
#include "Utils.h"

////////////////////////////////////////////////////////////////////////////////////////
// define

#define CMD_NONE        0
#define CMD_LINK        1
#define CMD_UNLINK      2

////////////////////////////////////////////////////////////////////////////////////////
// operation

bool CDmrmmdvmProtocol::Initialize(const char *type, const EProtocol ptype, const uint16_t port, const bool has_ipv4, const bool has_ipv6)
{
	// optional, 0 or left out drops callers without a DMR ID
	m_DefaultId = g_Configure.Contains(g_Keys.mmdvm.fallbackdmrid) ? g_Configure.GetUnsigned(g_Keys.mmdvm.fallbackdmrid) : 0;
	// RequireAuth defaults to true; only disabled when explicitly set to false
	m_RequireAuth = !g_Configure.GetData().contains(g_Keys.mmdvm.requireauth) || g_Configure.GetBoolean(g_Keys.mmdvm.requireauth);
	LoadDynamicTimeout();
	// base class
	if (! CProtocol::Initialize(type, ptype, port, has_ipv4, has_ipv6))
		return false;

	// update time
	m_LastKeepaliveTime.start();

	// load user passwords from config
	{
		const auto &jdata = g_Configure.GetData();
		for (auto it = jdata.begin(); it != jdata.end(); ++it)
		{
			const std::string &key = it.key();
			if (key.substr(0, 9) == "mmdvmUsr_")
			{
				std::string idOrCs = key.substr(9);
				std::string password = it.value().get<std::string>();
				// check if it's numeric (DMR ID) or callsign
				bool isNumeric = !idOrCs.empty() && std::all_of(idOrCs.begin(), idOrCs.end(), ::isdigit);
				if (isNumeric)
				{
					uint32_t baseId = (uint32_t)std::stoul(idOrCs);
					m_Passwords[baseId] = password;
					std::cout << "MMDVM: loaded user DMR ID " << baseId << std::endl;
				}
				else
				{
					// resolve callsign to DMR ID
					// Build CCallsign outside lock — its constructor acquires g_LDid internally
					UCallsign csKey = CCallsign(idOrCs).GetKey();
					g_LDid.Lock();
					uint32_t dmrid = g_LDid.FindDmrid(csKey);
					g_LDid.Unlock();
					if (dmrid != 0)
					{
						m_Passwords[dmrid] = password;
						std::cout << "MMDVM: loaded user " << idOrCs << " (DMR ID " << dmrid << ")" << std::endl;
					}
					else
					{
						std::cerr << "MMDVM: WARNING - cannot resolve callsign '" << idOrCs << "' to DMR ID (not in database)" << std::endl;
					}
				}
			}
		}
		if (!m_RequireAuth)
			std::cout << "MMDVM: authentication disabled (RequireAuth = false)" << std::endl;
		else if (m_Passwords.empty() && !g_Credentials.Enabled())
			std::cout << "MMDVM: no users configured, all logins rejected" << std::endl;
		else
			std::cout << "MMDVM: " << m_Passwords.size() << " user(s) configured" << (g_Credentials.Enabled() ? g_Credentials.ByProgram() ? ", more from a program" : ", more in the credential database" : "") << std::endl;
	}

	// BlockProtocols: urfd.ini had the key, but nothing read it before 4.20.0
	ParseBlockProtocols("mmdvmBlockProtocols", "MMDVM");
	SaveBlockDefaults();

	// load TG mappings
	m_TGMap.LoadFromConfig("mmdvm", "MMDVM");

	// done
	return true;
}



////////////////////////////////////////////////////////////////////////////////////////
// task

void CDmrmmdvmProtocol::Task(void)
{
	CBuffer   Buffer;
	CIp       Ip;
	CCallsign Callsign;
	int       iRssi;
	uint8_t     Cmd;
	uint8_t     CallType;
	uint8_t     Slot;
	uint32_t  rawDmrId = 0;
	std::unique_ptr<CDvHeaderPacket>  Header;
	std::unique_ptr<CDvFramePacket>   LastFrame;
	std::array<std::unique_ptr<CDvFramePacket>, 3> Frames;

	// handle incoming packets
	if ( ReceiveDS(Buffer, Ip, WaitTime()) )
	{
		//Buffer.DebugDump(g_Reflector.m_DebugFile);
		RefreshOwnCall(Buffer, Ip);
		// crack the packet
		if ( OnPrivatePacketIn(Buffer, Ip) )
		{
			// done
		}
		else if ( IsValidDvFramePacket(Ip, Buffer, Header, Frames) )
		{
			// none while the call waits for its first voice
			for ( int i = 0; i < 3; i++ )
			{
				if ( Frames.at(i) )
					OnDvFramePacketIn(Frames.at(i), &Ip);
			}
		}
		else if ( IsValidDvHeaderPacket(Buffer, Header, &Cmd, &CallType, &Slot) )
		{
			// callsign muted?
			if ( g_GateKeeper.MayTransmit(Header->GetMyCallsign(), Ip, EProtocol::dmrmmdvm) )
			{
				// extract source TG from DMRD packet
				uint32_t srcTG = MAKEDWORD(MAKEWORD(Buffer.data()[10],Buffer.data()[9]),MAKEWORD(Buffer.data()[8],0));
				OnDvHeaderPacketIn(Header, Ip, Cmd, CallType, Slot, srcTG);
			}
		}
		else if ( IsValidDvLastFramePacket(Buffer, LastFrame) )
		{
			if ( ! DropPendingCall(LastFrame->GetStreamId(), Ip, "ended") )
				OnDvFramePacketIn(LastFrame, &Ip);
		}
		else if ( IsValidConnectPacket(Buffer, &Callsign, Ip, &rawDmrId) )
		{
			std::cout << "MMDVM: connect from " << Callsign << " at " << Ip << std::endl;

			// callsign authorized?
			if ( g_GateKeeper.MayLink(Callsign, Ip, EProtocol::dmrmmdvm) )
			{
				// acknowledge the request with per-connection salt
				uint32_t salt = m_Rng();
				m_PendingAuth[PendingAuthKey(rawDmrId, Ip)] = { salt, std::chrono::steady_clock::now() };
				if ( m_RequireAuth )
					PrefetchPassword(ResolveBaseId(rawDmrId));
				EncodeConnectAckPacket(&Buffer, Callsign, salt);
				Send(Buffer, Ip);
			}
			else
			{
				// deny the request
				EncodeNackPacket(&Buffer, Callsign);
				Send(Buffer, Ip);
			}

		}
		else if ( IsConnectPacket(Buffer) )
		{
			// a login with an id not in the DMR ID database: refuse it, or
			// MMDVMHost retries forever without telling why (the NAK is
			// shorter than the request, nothing to amplify)
			EncodeNackPacket(&Buffer, Callsign);
			Send(Buffer, Ip);
		}
		else if ( IsValidAuthenticationPacket(Buffer, &Callsign, Ip, &rawDmrId) )
		{
			std::cout << "MMDVM: auth from " << Callsign << " at " << Ip << std::endl;

			// verify authentication
			auto login = CDmrmmdvmClient::ELogin::open;
			bool unchecked = false;
			bool authOk = m_RequireAuth ? VerifyAuthHash(rawDmrId, Ip, Buffer.data() + 8, login, unchecked) : true;

			if (authOk && g_GateKeeper.MayLink(Callsign, Ip, EProtocol::dmrmmdvm))
			{
				// acknowledge the request
				EncodeAckPacket(&Buffer, Callsign);
				Send(Buffer, Ip);

				// add client, replacing any stale entry with a different port
				CClients *clients = g_Reflector.GetClients();
				std::shared_ptr<CClient>client = clients->FindClient(Callsign, Ip, EProtocol::dmrmmdvm);
				if ( client == nullptr )
				{
					// find and remove stale client with same raw DMR ID but different port (NAT rebind)
					// preserve slot module links and TGs across reconnect
					// one that still pings is another hotspot with the same ID, both stay
					std::shared_ptr<CClient> stale;
					double silence = DMRMMDVM_REPLACE_SILENCE;
					for ( auto it = clients->begin(); it != clients->end(); it++ )
					{
						if ( (*it)->GetProtocol() != EProtocol::dmrmmdvm )
							continue;
						const auto *mmdvm = static_cast<const CDmrmmdvmClient *>((*it).get());
						// the one silent for longest
						if ( mmdvm->GetRawDmrId() == rawDmrId && mmdvm->SilentFor() >= silence )
						{
							stale = *it;
							silence = mmdvm->SilentFor();
						}
					}

					std::cout << "MMDVM: login " << Callsign << " at " << Ip << std::endl;
					auto newClient = std::make_shared<CDmrmmdvmClient>(Callsign, Ip);
					newClient->SetRawDmrId(rawDmrId);
					newClient->SetLogin(login);
					if ( stale )
					{
						std::cout << "MMDVM: replacing stale " << stale->GetCallsign() << " at " << stale->GetIp() << " with " << Ip << std::endl;
						newClient->CopySlots(*static_cast<CDmrmmdvmClient*>(stale.get()));
						clients->RemoveClient(stale);
					}
					clients->AddClient(newClient);
				}
				else
				{
					client->Alive();
					static_cast<CDmrmmdvmClient *>(client.get())->SetLogin(login);
				}
				g_Reflector.ReleaseClients();
			}
			else
			{
				if (!authOk && !unchecked && RejectLog("MMDVM: failed logins", Ip.GetAddress()))
					std::cout << "MMDVM: auth FAILED for " << Callsign << " (DMR ID " << rawDmrId << ") at " << Ip << std::endl;
				// deny the request
				EncodeNackPacket(&Buffer, Callsign);
				Send(Buffer, Ip);
			}

		}
		else if ( IsValidDisconnectPacket(Buffer, &Callsign, &rawDmrId) )
		{
			std::cout << "MMDVM: disconnect from " << Callsign << " at " << Ip << std::endl;

			// find client & remove it, the one that logged in with this id
			CClients *clients = g_Reflector.GetClients();
			std::shared_ptr<CClient>client = clients->FindClient(Ip, EProtocol::dmrmmdvm);
			if ( (client != nullptr) && (static_cast<CDmrmmdvmClient *>(client.get())->GetRawDmrId() == rawDmrId) )
			{
				if ( client->InPrivateCall() )
				{
					// a private call of its own would keep it: ended first
					g_Reflector.ReleaseClients();
					CloseStreamsOf(Ip);
					clients = g_Reflector.GetClients();
				}
				clients->RemoveClient(client);
			}
			g_Reflector.ReleaseClients();
		}
		else if ( IsValidConfigPacket(Buffer, &Callsign, Ip) )
		{
			// parse config before ACK (EncodeAckPacket overwrites the buffer);
			// only a logged in hotspot gets an answer
			if ( ParseConfigPacket(Buffer, Ip) )
			{
				EncodeAckPacket(&Buffer, Callsign);
				Send(Buffer, Ip);
			}
		}
		else if ( IsValidKeepAlivePacket(Buffer, &Callsign) )
		{
			//std::cout << "DMRmmdvm keepalive packet from " << Callsign << " at " << Ip << std::endl;

			// find all clients with that callsign & ip and keep them alive
			CClients *clients = g_Reflector.GetClients();
			auto it = clients->begin();
			std::shared_ptr<CClient>client = nullptr;
			bool known = false;
			while ( (client = clients->FindNextClient(Callsign, Ip, EProtocol::dmrmmdvm, it)) != nullptr )
			{
				// acknowledge
				EncodeKeepAlivePacket(&Buffer, client);
				Send(Buffer, Ip);

				// and mark as alive
				client->Alive();
				known = true;
			}
			g_Reflector.ReleaseClients();
			if ( !known )
			{
				// a hotspot from before a restart: it logs in again at once, not only after its own timeout
				EncodeNackPacket(&Buffer, Callsign);
				Send(Buffer, Ip);
			}
		}
		else if ( IsValidRssiPacket(Buffer, &Callsign, &iRssi) )
		{
			// std::cout << "DMRmmdvm RSSI packet from " << Callsign << " at " << Ip << std::endl

			// ignore...
		}
		else if ( IsValidOptionPacket(Buffer, &Callsign, &rawDmrId) )
		{
			std::cout << "MMDVM: options from " << Callsign << " at " << Ip << std::endl;

			// static TGs (TS1=.. / TS2=..) of a logged in hotspot
			CClients *clients = g_Reflector.GetClients();
			std::shared_ptr<CClient>client = clients->FindClient(Ip, EProtocol::dmrmmdvm);
			if ( (client != nullptr) && (static_cast<CDmrmmdvmClient *>(client.get())->GetRawDmrId() == rawDmrId) )
				ApplyOptions(static_cast<CDmrmmdvmClient *>(client.get()), std::string((const char *)Buffer.data() + 8, Buffer.size() - 8));
			g_Reflector.ReleaseClients();

			// acknowledge the request
			EncodeAckPacket(&Buffer, Callsign);
			Send(Buffer, Ip);
		}
		else if ( Buffer.size() != 55 )
		{
			std::string title("Unknown DMRMMDVM packet from ");
			title += Ip.GetAddress();
		}
	}

	// handle end of streaming timeout
	CheckStreamsTimeout();
	CheckPendingCalls();
	CheckPrivate();
	// the TGs booked for the MMDVMClient links, every second
	if ( m_LinkTGsTime.time() >= 1.0 )
	{
		UpdateLinkTGs();
		m_LinkTGsTime.start();
	}
	// every second, every 100 ms while an expired module waits for the end of a
	// call going out (the pause before the next one may be short)
	if ( m_DynamicCheckTime.time() >= (m_DynamicWaiting ? 0.1 : 1.0) )
	{
		// the admin's dynamic TGs (their TTL) and the hotspots' dynamic modules
		m_TGMap.PurgeExpired();
		CheckDynamicTimeouts();
		m_DynamicCheckTime.start();
	}

	// handle queue from reflector
	HandleQueue();


	// keep client alive
	if ( m_LastKeepaliveTime.time() > DMRMMDVM_KEEPALIVE_PERIOD )
	{
		//
		HandleKeepalives();

		// update time
		m_LastKeepaliveTime.start();
	}

	// cleanup stale pending auth entries
	CleanupPendingAuth();

}

////////////////////////////////////////////////////////////////////////////////////////
// streams helpers

void CDmrmmdvmProtocol::OnDvHeaderPacketIn(std::unique_ptr<CDvHeaderPacket> &Header, const CIp &Ip, uint8_t cmd, uint8_t CallType, uint8_t slot, uint32_t sourceTG)
{
	bool lastheard = false;

	// find the stream
	auto stream = GetStream(Header->GetStreamId(), &Ip);	// a repeated header of its own stream
	auto pending = m_PendingCalls.find(Header->GetStreamId());
	if ( stream )
	{
		// stream already open: a repeated header, nothing to do (it does not keep
		// the stream alive, the voice does)
	}
	else if ( pending != m_PendingCalls.end() && pending->second.ip == Ip )
	{
		// header repeated while the call waits for its first voice
		pending->second.lastPacket.start();
	}
	else
	{
		CCallsign my(Header->GetMyCallsign());
		CCallsign rpt1(Header->GetRpt1Callsign());
		CCallsign rpt2(Header->GetRpt2Callsign());
		if (slot < DMR_SLOT1 || slot > DMR_SLOT2) slot = DMR_SLOT2;
		// the TG this slot answers on, TG9 for XLX style links
		const uint32_t slotTG = SlotTGForLink(sourceTG, CallType);
		// no stream open yet, open a new one
		// firstfind this client
		std::shared_ptr<CClient>client = g_Reflector.GetClients()->FindClient(Ip, EProtocol::dmrmmdvm);
		if ( client )
		{
			auto *mmdvm = static_cast<CDmrmmdvmClient*>(client.get());
			Heard(*Header, *mmdvm, slot);
			char targetMod = rpt2.GetCSModule();
			bool closedTarget = false;	// the dialled module is closed to MMDVM
			bool slotsChanged = false;	// a dynamic module linked or dropped
			const auto &cs = client->GetCallsign();
			auto may = CAccess::EAnswer::yes;

			if ( cmd == CMD_UNLINK )
			{
				// TG 4000 drops the slot's dynamic module, the static ones stay
				const char dyn = mmdvm->GetSlotDynamic(slot);
				if ( dyn != ' ' )
				{
					std::cout << "MMDVM: " << cs << " TS" << (int)slot << " unlinking from module " << dyn << std::endl;
					mmdvm->ClearSlotDynamic(slot);
					slotsChanged = true;
				}
				targetMod = ' ';
			}
			else if ( targetMod != ' ' && g_Reflector.IsValidModule(targetMod) && !g_Reflector.IsModuleOpenTo(targetMod, EProtocol::dmrmmdvm) )
			{
				// a module closed to MMDVM ([Modules] Protocols<M>) drops the call, it
				// does not go out on the slot's module instead
				closedTarget = true;
				g_Reflector.MayLinkModule(targetMod, EProtocol::dmrmmdvm);	// logs the refusal
			}
			else if ( targetMod != ' ' && g_Reflector.IsValidModule(targetMod) && CAccess::EAnswer::yes != (may = g_Access.MayListen(cs, EProtocol::dmrmmdvm, targetMod, Ip, true, mmdvm)) )
			{
				// the same for one the hotspot may not listen on ([Access])
				closedTarget = true;
				if ( CAccess::IsUndecided(may) )
					client->DropStream(Header->GetStreamId());
			}
			else if ( targetMod != ' ' )
			{
				const uint8_t onSlot = mmdvm->SlotOfModule(targetMod);
				if ( onSlot == slot || (onSlot != 0 && mmdvm->GetSlotDynamic(onSlot) != targetMod) )
				{
					// linked already (a static module of the other slot stays there,
					// its calls come back on that slot); a call on another TG of the
					// module, or on TG9 after an XLX link, is answered on that TG
					if ( slotTG != 0 && onSlot == slot && slotTG != mmdvm->GetSlotTG(slot, targetMod) )
						mmdvm->SetSlotTG(slot, targetMod, slotTG);
				}
				else if ( g_Reflector.MayLinkModule(targetMod, EProtocol::dmrmmdvm) )
				{
					// the slot's dynamic module, taken from the other slot if it was there
					if ( onSlot != 0 )
						mmdvm->ClearSlotDynamic(onSlot);
					const char dyn = mmdvm->GetSlotDynamic(slot);
					std::cout << "MMDVM: " << cs << " TS" << (int)slot << ((dyn == ' ') ? " linking on module " : " switching to module ") << targetMod << " (TG" << sourceTG << ")" << std::endl;
					mmdvm->SetSlotDynamic(slot, targetMod, slotTG);
					slotsChanged = true;
				}
				else
				{
					std::cout << "MMDVM: " << rpt1 << " TS" << (int)slot << " link attempt on a non-existing module" << std::endl;
					targetMod = ' ';
				}
			}

			if ( !closedTarget )
			{
				// a TG that maps to no module goes to the module the slot is busy
				// with, else its dynamic one, else its first static one; it answers
				// on that TG from now on
				if ( targetMod == ' ' && cmd != CMD_UNLINK && CallType == DMR_GROUP_CALL )
				{
					targetMod = SlotActiveModule(mmdvm, slot);
					if ( targetMod != ' ' && slotTG != 0 && slotTG != mmdvm->GetSlotTG(slot, targetMod) )
						mmdvm->SetSlotTG(slot, targetMod, slotTG);
				}
				Header->SetRpt2Module(targetMod);
				rpt2.SetCSModule(targetMod);
			}
			if ( slotsChanged )
				NotifyNodeUpdated(*client);

			// and now, re-check module is valid && that it's not a private call
			if ( !closedTarget && g_Reflector.IsValidModule(rpt2.GetCSModule()) && (CallType == DMR_GROUP_CALL) )
			{
				// yes, the stream opens with the first voice (OpenPendingCall())
				const uint16_t sid = Header->GetStreamId();
				SPendingCall &call = m_PendingCalls[sid];
				call.header = std::move(Header);
				call.ip = Ip;
				call.sourceTG = sourceTG;
				call.my = my;
				call.rpt1 = rpt1;
				call.rpt2 = rpt2;
				call.slot = slot;
				call.zeroFrames = 0;
				call.lastPacket.start();
			}
		}
		else
		{
			lastheard = true;
		}

		// release
		g_Reflector.ReleaseClients();

		// update last heard
		if ( lastheard )
		{
			g_Reflector.GetUsers()->Hearing(my, rpt1, rpt2, "MMDVM");
			g_Reflector.ReleaseUsers();
		}
	}
}

// the first voice of a waiting call: its stream opens now
void CDmrmmdvmProtocol::OpenPendingCall(uint16_t streamId)
{
	auto it = m_PendingCalls.find(streamId);
	if ( it == m_PendingCalls.end() )
		return;
	SPendingCall call = std::move(it->second);
	m_PendingCalls.erase(it);

	bool lastheard = false;
	std::shared_ptr<CClient>client = g_Reflector.GetClients()->FindClient(call.ip, EProtocol::dmrmmdvm);
	if ( client )
	{
		auto stream = g_Reflector.OpenStream(call.header, client);
		if ( stream )
		{
			// the slot carries this call: nothing else goes out on it meanwhile
			auto *mmdvm = static_cast<CDmrmmdvmClient *>(client.get());
			mmdvm->SetSlotOwner(call.slot, call.rpt2.GetCSModule());
			// a call of the hotspot on its dynamic module keeps it: the time
			// counts again from the end of the call (CheckDynamicTimeouts)
			if ( call.rpt2.GetCSModule() == mmdvm->GetSlotDynamic(call.slot) )
			{
				mmdvm->TouchSlotDynamic(call.slot);
				// the dashboard leaves the time out while it talks
				if ( !mmdvm->SwapSlotDynamicTalking(call.slot, true) && mmdvm->DynamicTimeout() != 0 )
					NotifyNodeUpdated(*client);
			}
			// keep the handle
			m_Streams[stream->GetStreamId()] = stream;
			if (call.sourceTG != 0)
				stream->SetSourceTG(call.sourceTG);
			lastheard = true;
		}
	}
	g_Reflector.ReleaseClients();

	if ( lastheard )
	{
		g_Reflector.GetUsers()->Hearing(call.my, call.rpt1, call.rpt2, "MMDVM");
		g_Reflector.ReleaseUsers();
	}
}

// a waiting call that ends or times out without voice: no stream, no last heard
bool CDmrmmdvmProtocol::DropPendingCall(uint16_t streamId, const CIp &Ip, const char *why)
{
	auto it = m_PendingCalls.find(streamId);
	if ( it == m_PendingCalls.end() || !(it->second.ip == Ip) )
		return false;
	std::cout << "MMDVM: call from " << it->second.my << " to TG" << it->second.sourceTG << " " << why << " without voice (" << it->second.zeroFrames << " zero frames), ignored" << std::endl;
	m_PendingCalls.erase(it);
	return true;
}

void CDmrmmdvmProtocol::CheckPendingCalls(void)
{
	for ( auto it = m_PendingCalls.begin(); it != m_PendingCalls.end(); )
	{
		auto next = std::next(it);
		if ( it->second.lastPacket.time() > STREAM_TIMEOUT )
			DropPendingCall(it->first, it->second.ip, "timed out");
		it = next;
	}
}

////////////////////////////////////////////////////////////////////////////////////////
// private calls (DmrPrivate.h)

void CDmrmmdvmProtocol::Heard(const CDvHeaderPacket &header, CClient &client, uint8_t slot)
{
	static_cast<CDmrmmdvmClient &>(client).SetLastSlot(slot);
	CDmrPrivateProtocol::Heard(header, client, slot);
}

SSlotOwner *CDmrmmdvmProtocol::SlotOwner(CClient &client, uint8_t slot) const
{
	return static_cast<CDmrmmdvmClient &>(client).SlotOwner(slot);
}

// a text links no module: only one the hotspot has already
char CDmrmmdvmProtocol::GroupTextModule(const CClient &client, uint8_t slot, uint32_t tg) const
{
	const auto &mmdvm = static_cast<const CDmrmmdvmClient &>(client);
	if ( 4000 == tg )
		return ' ';
	char mod = CallTGToModule(tg);
	if ( ' ' == mod )
		mod = SlotActiveModule(&mmdvm, slot);
	return (' ' != mod && mmdvm.SlotOfModule(mod)) ? mod : ' ';
}

uint32_t CDmrmmdvmProtocol::GroupTextTG(const CClient &client, char module, uint8_t &slot) const
{
	const auto &mmdvm = static_cast<const CDmrmmdvmClient &>(client);
	slot = mmdvm.SlotOfModule(module);
	return slot ? GetClientTGForModule(&mmdvm, module, slot) : 0;
}

bool CDmrmmdvmProtocol::IsCommand(uint32_t dst) const
{
	return (dst >= 4000 && dst < 4027) || DmrDstIdToModule(dst) != ' ';
}

void CDmrmmdvmProtocol::SendPrivate(CBuffer &dmrd, CClient &client)
{
	SetRepeaterId(dmrd, static_cast<CDmrmmdvmClient &>(client).GetRawDmrId());
	Send(dmrd, client.GetIp());
}

// a hotspot logged in with the ID, or with the ID and a two digit suffix; not a
// repeater, whose ID has six digits
std::shared_ptr<CClient> CDmrmmdvmProtocol::FindStation(const SStationId &id, uint8_t &slot)
{
	if ( id.dmrid < 1000000 )
		return nullptr;
	for ( const auto &client : g_Reflector.GetLockedClients().OfProtocol(EProtocol::dmrmmdvm) )
	{
		const auto *mmdvm = static_cast<const CDmrmmdvmClient *>(client.get());
		if ( ResolveBaseId(mmdvm->GetRawDmrId()) == id.dmrid )
		{
			slot = mmdvm->GetLastSlot();
			return client;
		}
	}
	return nullptr;
}

////////////////////////////////////////////////////////////////////////////////////////
// queue helper

void CDmrmmdvmProtocol::HandleQueue(void)
{
	while (! m_Queue.IsEmpty())
	{
		// get the packet
		auto packet = m_Queue.Pop();

		// get our sender's id
		const auto mod = packet->GetPacketModule();
		if ( IsPrivateCode(mod) )
		{
			HandlePrivatePacket(*packet);
			continue;
		}

		// determine outbound slot from TGMap
		uint8_t outSlot = m_TGMap.ModuleToTimeslot(mod);
		if (outSlot == 0) outSlot = DMR_SLOT2;  // default TS2
		SCacheKey cacheKey{mod, outSlot};

		// encode
		CBuffer buffer;

		// header and terminator are built per-client (LC payload contains DstId)
		// voice frames are built once and patched per-client (only DMRD header bytes)
		bool isHeader = packet->IsDvHeader();
		bool isTerminator = !isHeader && packet->IsLastPacket();

		if ( isHeader )
		{
			// a talker without a DMR ID (registered in no ID database) does not go out,
			// unless FallbackDmrId is set, as on the DMR networks (MMDVMClient) and NXDN
			auto &cache = m_StreamsCache[cacheKey];
			const auto &hdr = (const CDvHeaderPacket &)*packet.get();
			cache.m_bDropped = (0 == hdr.GetMyCallsign().GetDmrid()) && (0 == m_DefaultId);
			if ( cache.m_bDropped )
			{
				static std::set<char> warned;
				if (warned.insert(mod).second)
					std::cout << "MMDVM: dropping outbound stream from " << hdr.GetMyCallsign() << " on module " << mod << " - no DMR ID" << std::endl;
				continue;
			}
			// update local stream cache
			StartCache(cache, hdr);
		}
		// a stream without a DMR ID: its frames and its end as well
		else if ( m_StreamsCache[cacheKey].m_bDropped )
		{
			continue;
		}
		else
		{
			// voice frame — update local stream cache or encode triplet; also
			// the last one, DMR+ sends voice with it (a DMR terminator has
			// none, sub id 0): its burst goes out before the terminator
			CBuffer out;
			if ( EncodeBurst(m_StreamsCache[cacheKey], *packet, &out, m_DefaultId) )
			{
				// send voice to all linked clients, patching DstId and rptrId per-client;
				// gathered under the clients lock and sent after it
				std::vector<std::pair<CBuffer, CIp>> outbox;
				CClients *clients = g_Reflector.GetClients();
				for ( const auto &client : clients->OfProtocol(EProtocol::dmrmmdvm) )
				{
					auto *mmdvm = static_cast<CDmrmmdvmClient*>(client.get());
					if ( const uint8_t clientSlot = TakeSlotFor(mmdvm, mod) )
					{
						uint32_t clientTG = GetClientTGForModule(mmdvm, mod, clientSlot);
						AddressTo(out, clientSlot, clientTG, mmdvm->GetRawDmrId());
						outbox.emplace_back(out, client->GetIp());
					}
				}
				g_Reflector.ReleaseClients();
				Send(outbox);
			}
		}

		// header and terminator: build per-client with correct DstId in LC payload
		if ( isHeader || isTerminator )
		{
			std::vector<std::pair<CBuffer, CIp>> outbox;
			CClients *clients = g_Reflector.GetClients();
			for ( const auto &client : clients->OfProtocol(EProtocol::dmrmmdvm) )
			{
				auto *mmdvm = static_cast<CDmrmmdvmClient*>(client.get());
				if ( const uint8_t clientSlot = TakeSlotFor(mmdvm, mod) )
				{
					uint32_t clientTG = GetClientTGForModule(mmdvm, mod, clientSlot);

					// temporarily patch the header's DstId for this client
					CDvHeaderPacket &hdr = isHeader
						? (CDvHeaderPacket &)*packet.get()
						: m_StreamsCache[cacheKey].m_dvHeader;

					// save and override Rpt2 module's DstId via TG map isn't enough —
					// we need to pass the actual TG to the encoder
					CBuffer out;
					if ( isHeader )
					{
						EncodeMMDVMHeaderPacket(hdr, m_StreamsCache[cacheKey].m_uiSeqId, &out, clientTG, m_DefaultId);
					}
					else
					{
						EncodeLastMMDVMPacket(hdr, m_StreamsCache[cacheKey].m_uiSeqId, &out, clientTG, m_DefaultId);
					}

					// patch timeslot and rptrId
					AddressTo(out, clientSlot, clientTG, mmdvm->GetRawDmrId());
					outbox.emplace_back(std::move(out), client->GetIp());
				}
			}
			g_Reflector.ReleaseClients();
			Send(outbox);

			if ( isHeader )
				m_StreamsCache[cacheKey].m_uiSeqId = 1;
			else
				m_StreamsCache[cacheKey].m_uiSeqId = (m_StreamsCache[cacheKey].m_uiSeqId + 1) & 0xFF;
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////
// keepalive helpers

void CDmrmmdvmProtocol::HandleKeepalives(void)
{
	// DMR MMDVM protocol keepalive request is client tasks
	// here, just check that all clients are still alive
	// and disconnect them if not

	// iterate on clients
	CClients *clients = g_Reflector.GetClients();
	auto it = clients->begin();
	std::shared_ptr<CClient>client = nullptr;
	while ( (client = clients->FindNextClient(EProtocol::dmrmmdvm, it)) != nullptr )
	{
		// is this client busy ?
		if ( client->IsAMaster() )
		{
			// yes, just tickle it
			client->Alive();
		}
		// check it's still with us
		else if ( !client->IsAlive() )
		{
			// no, disconnect
			CBuffer disconnect;
			Send(disconnect, client->GetIp());

			// remove it
			std::cout << "MMDVM: " << client->GetCallsign() << " keepalive timeout" << std::endl;
			clients->RemoveClient(client);
		}

	}
	g_Reflector.ReleaseClients();
}

void CDmrmmdvmProtocol::CheckDynamicTimeouts(void)
{
	m_DynamicWaiting = false;
	// [MMDVM]'s own clients only (EProtocol::dmrmmdvm): they keep its DynamicTimeout
	if ( CDmrmmdvmClient::s_DynamicTimeout == 0 )
		return;
	CClients *clients = g_Reflector.GetClients();
	auto it = clients->begin();
	std::shared_ptr<CClient>client = nullptr;
	while ( (client = clients->FindNextClient(EProtocol::dmrmmdvm, it)) != nullptr )
	{
		auto *mmdvm = static_cast<CDmrmmdvmClient *>(client.get());
		bool changed = false;
		for ( uint8_t slot = DMR_SLOT1; slot <= DMR_SLOT2; slot++ )
		{
			const char dyn = mmdvm->GetSlotDynamic(slot);
			if ( dyn == ' ' )
				continue;
			// the hotspot talks on it: the time starts when its call ends
			if ( client->GetModuleMastered() == dyn )
			{
				mmdvm->TouchSlotDynamic(slot);
				mmdvm->SwapSlotDynamicTalking(slot, true);
				continue;
			}
			if ( mmdvm->SwapSlotDynamicTalking(slot, false) )
				changed = true;	// its call ended: the new expiry to the dashboard
			if ( !mmdvm->IsSlotDynamicExpired(slot) )
				continue;
			// a call from the module going out on the slot right now ends first
			// (its stream closes, a gap in it does not end it); calls coming in
			// do not keep the module, a pause between them drops it
			if ( mmdvm->GetSlotOwner(slot) == dyn )
			{
				auto stream = g_Reflector.GetStream(dyn);
				if ( stream && stream->IsOpen() )
				{
					m_DynamicWaiting = true;
					continue;
				}
			}
			// the hotspot keyed up on it and its call waits for the first voice
			if ( HasPendingCall(client->GetIp(), slot, dyn) )
				continue;
			// [MMDVM]'s DynamicTimeout: an [MMDVM] client, which does not override DynamicTimeout()
			std::cout << "MMDVM: " << client->GetCallsign() << " TS" << (int)slot << " dynamic module " << dyn << " expired after " << (CDmrmmdvmClient::s_DynamicTimeout / 60) << " min" << std::endl;
			mmdvm->ClearSlotDynamic(slot);
			changed = true;
		}
		if ( changed )
			NotifyNodeUpdated(*client);
	}
	g_Reflector.ReleaseClients();
}

void CDmrmmdvmProtocol::LoadDynamicTimeout(bool notify)
{
	// a slot's dynamic module goes after this many minutes without a call of the
	// hotspot on it, as on BrandMeister; 0 keeps it until TG 4000 or another one
	const unsigned timeout = 60 * (g_Configure.Contains(g_Keys.mmdvm.dynamictimeout) ? g_Configure.GetUnsigned(g_Keys.mmdvm.dynamictimeout) : DMRMMDVM_DYNAMIC_TIMEOUT);
	const unsigned old = CDmrmmdvmClient::s_DynamicTimeout.exchange(timeout);
	if ( !notify || old == timeout )
		return;
	// a reload with another time: the dashboards get the new expiry of every hotspot
	CClients *clients = g_Reflector.GetClients();
	auto it = clients->begin();
	std::shared_ptr<CClient>client = nullptr;
	while ( (client = clients->FindNextClient(EProtocol::dmrmmdvm, it)) != nullptr )
	{
		const auto *mmdvm = static_cast<const CDmrmmdvmClient *>(client.get());
		if ( mmdvm->GetSlotDynamic(1) != ' ' || mmdvm->GetSlotDynamic(2) != ' ' )
			NotifyNodeUpdated(*client);
	}
	g_Reflector.ReleaseClients();
}

bool CDmrmmdvmProtocol::HasPendingCall(const CIp &ip, uint8_t slot, char module) const
{
	for ( const auto &p : m_PendingCalls )
		if ( p.second.ip == ip && p.second.slot == slot && p.second.rpt2.GetCSModule() == module )
			return true;
	return false;
}

void CDmrmmdvmProtocol::NotifyNodeUpdated(const CClient &client)
{
	CNotifierManager::Instance().Dispatch("client_updated", [&]() -> nlohmann::json { return NodeJson(client); });
}

////////////////////////////////////////////////////////////////////////////////////////
// packet decoding helpers

bool CDmrmmdvmProtocol::IsValidKeepAlivePacket(const CBuffer &Buffer, CCallsign *callsign)
{
	uint8_t tag[] = { 'R','P','T','P','I','N','G' };

	bool valid = false;
	if ( (Buffer.size() == 11) && (Buffer.Compare(tag, sizeof(tag)) == 0) )
	{
		uint32_t uiRptrId = MAKEDWORD(MAKEWORD(Buffer.data()[10],Buffer.data()[9]),MAKEWORD(Buffer.data()[8],Buffer.data()[7]));
		callsign->SetDmrid(uiRptrId, true);

		valid = callsign->IsValid();
		if (!valid && uiRptrId > 9999999)
		{
			callsign->SetDmrid(uiRptrId / 100, true);
	
			valid = callsign->IsValid();
		}
	}
	return valid;
}

bool CDmrmmdvmProtocol::IsConnectPacket(const CBuffer &Buffer)
{
	uint8_t tag[] = { 'R','P','T','L' };

	return (Buffer.size() == 8) && (Buffer.Compare(tag, sizeof(tag)) == 0);
}

bool CDmrmmdvmProtocol::IsValidConnectPacket(const CBuffer &Buffer, CCallsign *callsign, const CIp &Ip, uint32_t *rawDmrId)
{
	bool valid = false;
	if ( IsConnectPacket(Buffer) )
	{
		uint32_t uiRptrId = MAKEDWORD(MAKEWORD(Buffer.data()[7],Buffer.data()[6]),MAKEWORD(Buffer.data()[5],Buffer.data()[4]));
		*rawDmrId = uiRptrId;
		callsign->SetDmrid(uiRptrId, true);

		valid = callsign->IsValid();
		// Extended DMR ID (9 digits) may not be in DB — try base ID
		if (!valid && uiRptrId > 9999999)
		{
			uint32_t baseId = uiRptrId / 100;
			callsign->SetDmrid(baseId, true);
	
			valid = callsign->IsValid();
		}
		if ( !valid)
		{
			if (RejectLog("MMDVM: invalid callsigns", Ip.GetAddress()))
				std::cout << "MMDVM: invalid callsign in RPTL from " << Ip << " CS:" << *callsign << " DMRID:" << callsign->GetDmrid() << std::endl;
		}
	}
	return valid;
}

bool CDmrmmdvmProtocol::IsValidAuthenticationPacket(const CBuffer &Buffer, CCallsign *callsign, const CIp &Ip, uint32_t *rawDmrId)
{
	uint8_t tag[] = { 'R','P','T','K' };

	bool valid = false;
	if ( (Buffer.size() == 40) && (Buffer.Compare(tag, sizeof(tag)) == 0) )
	{
		uint32_t uiRptrId = MAKEDWORD(MAKEWORD(Buffer.data()[7],Buffer.data()[6]),MAKEWORD(Buffer.data()[5],Buffer.data()[4]));
		*rawDmrId = uiRptrId;
		callsign->SetDmrid(uiRptrId, true);

		valid = callsign->IsValid();
		// Extended DMR ID (9 digits) may not be in DB — try base ID
		if (!valid && uiRptrId > 9999999)
		{
			uint32_t baseId = uiRptrId / 100;
			callsign->SetDmrid(baseId, true);
	
			valid = callsign->IsValid();
		}
		if ( !valid)
		{
			if (RejectLog("MMDVM: invalid callsigns", Ip.GetAddress()))
				std::cout << "MMDVM: invalid callsign in RPTK from " << Ip << " CS:" << *callsign << " DMRID:" << callsign->GetDmrid() << std::endl;
		}

	}
	return valid;
}

bool CDmrmmdvmProtocol::IsValidDisconnectPacket(const CBuffer &Buffer, CCallsign *callsign, uint32_t *rawDmrId)
{
	uint8_t tag[] = { 'R','P','T','C','L' };

	bool valid = false;
	// MMDVMHost and DMRGateway send the tag and the id, 9 bytes
	if ( (Buffer.size() >= 9) && (Buffer.size() <= 13) && (Buffer.Compare(tag, sizeof(tag)) == 0) )
	{
		uint32_t uiRptrId = MAKEDWORD(MAKEWORD(Buffer.data()[8],Buffer.data()[7]),MAKEWORD(Buffer.data()[6],Buffer.data()[5]));
		*rawDmrId = uiRptrId;
		callsign->SetDmrid(uiRptrId, true);

		valid = callsign->IsValid();
		if (!valid && uiRptrId > 9999999)
		{
			callsign->SetDmrid(uiRptrId / 100, true);
	
			valid = callsign->IsValid();
		}
	}
	return valid;
}

bool CDmrmmdvmProtocol::IsValidConfigPacket(const CBuffer &Buffer, CCallsign *callsign, const CIp &Ip)
{
	uint8_t tag[] = { 'R','P','T','C' };

	bool valid = false;
	if ( (Buffer.size() == 302) && (Buffer.Compare(tag, sizeof(tag)) == 0) )
	{
		uint32_t uiRptrId = MAKEDWORD(MAKEWORD(Buffer.data()[7],Buffer.data()[6]),MAKEWORD(Buffer.data()[5],Buffer.data()[4]));
		callsign->SetDmrid(uiRptrId, true);

		valid = callsign->IsValid();
		if (!valid && uiRptrId > 9999999)
		{
			callsign->SetDmrid(uiRptrId / 100, true);
	
			valid = callsign->IsValid();
		}
		if ( !valid)
		{
			if (RejectLog("MMDVM: invalid callsigns", Ip.GetAddress()))
				std::cout << "MMDVM: invalid callsign in RPTC from " << Ip << " CS:" << *callsign << " DMRID:" << callsign->GetDmrid() << std::endl;
		}

	}
	return valid;
}

bool CDmrmmdvmProtocol::IsValidOptionPacket(const CBuffer &Buffer, CCallsign *callsign, uint32_t *rawDmrId)
{
	uint8_t tag[] = { 'R','P','T','O' };

	bool valid = false;
	if ( (Buffer.size() >= 8) && (Buffer.Compare(tag, sizeof(tag)) == 0) )
	{
		uint32_t uiRptrId = MAKEDWORD(MAKEWORD(Buffer.data()[7],Buffer.data()[6]),MAKEWORD(Buffer.data()[5],Buffer.data()[4]));
		*rawDmrId = uiRptrId;
		callsign->SetDmrid(uiRptrId, true);

		valid = callsign->IsValid();
		if (!valid && uiRptrId > 9999999)
		{
			callsign->SetDmrid(uiRptrId / 100, true);
	
			valid = callsign->IsValid();
		}
	}
	return valid;
}

bool CDmrmmdvmProtocol::IsValidRssiPacket(const CBuffer &Buffer, CCallsign */*callsign*/, int */*rssi*/)
{
	uint8_t tag[] = { 'R','P','T','I','N','T','R' };

	bool valid = false;
	if ( (Buffer.size() == 17) && (Buffer.Compare(tag, sizeof(tag)) == 0) )
	{
		// ignore rest of it, as not used
		// dmrid is asci hex on 8 bytes
		// rssi is ascii :x-xx
		valid = true;
	}
	return valid;
}

bool CDmrmmdvmProtocol::IsValidDvHeaderPacket(const CBuffer &Buffer, std::unique_ptr<CDvHeaderPacket> &header, uint8_t *cmd, uint8_t *CallType, uint8_t *slot)
{
	uint8_t tag[] = { 'D','M','R','D' };

	*cmd = CMD_NONE;

	if ( (Buffer.size() == 55) && (Buffer.Compare(tag, sizeof(tag)) == 0) )
	{
		// frame details
		uint8_t uiFrameType = (Buffer.data()[15] & 0x30) >> 4;
		uint8_t uiSlot = (Buffer.data()[15] & 0x80) ? DMR_SLOT2 : DMR_SLOT1;
		uint8_t uiCallType = (Buffer.data()[15] & 0x40) ? DMR_PRIVATE_CALL : DMR_GROUP_CALL;
		uint8_t uiSlotType = Buffer.data()[15] & 0x0F;
		//std::cout << (int)uiSlot << std::endl;
		if ( (uiFrameType == DMRMMDVM_FRAMETYPE_DATASYNC) &&
				(uiSlotType == MMDVM_SLOTTYPE_HEADER) )
		{
			uint8_t dmrsync[7];
			if ( IsDataSync(Buffer, dmrsync) )
			{
				// get payload
				//CBPTC19696 bptc;
				//uint8_t lcdata[12];
				//bptc.decode(&(Buffer.data()[20]), lcdata);

				// crack DMR header
				//uint8_t uiSeqId = Buffer.data()[4];
				uint32_t uiDstId = MAKEDWORD(MAKEWORD(Buffer.data()[10],Buffer.data()[9]),MAKEWORD(Buffer.data()[8],0));
				uint16_t uiStreamId = DmrdStreamId(Buffer, uiSlot);

				// call type and slot
				*CallType = uiCallType;
				*slot = uiSlot;

				// the module of the TG (a group call: also the primary TG of a
				// MMDVMClient link, e.g. a TG booked dynamically on BrandMeister)
				const char dstModule = (uiCallType == DMR_GROUP_CALL) ? CallTGToModule(uiDstId) : DmrDstIdToModule(uiDstId);

				// link/unlink command ?
				if ( uiDstId == 4000 )
				{
					*cmd = CMD_UNLINK;
				}
				else if ( dstModule != ' ' )
				{
					*cmd = CMD_LINK;
				}
				else
				{
					*cmd = CMD_NONE;
				}

				// build DVHeader
				header = CrackHeader(Buffer, uiStreamId, dstModule);
				if ( header && header->IsValid() )
					return true;
			}
		}
	}
	return false;
}

bool CDmrmmdvmProtocol::IsValidDvFramePacket(const CIp &Ip, const CBuffer &Buffer, std::unique_ptr<CDvHeaderPacket> &header, std::array<std::unique_ptr<CDvFramePacket>, 3> &frames)
{
	uint8_t tag[] = { 'D','M','R','D' };

	if ( (Buffer.size() == 55) && (Buffer.Compare(tag, sizeof(tag)) == 0) )
	{
		// frame details
		uint8_t uiFrameType = (Buffer.data()[15] & 0x30) >> 4;
		uint8_t uiSlot = (Buffer.data()[15] & 0x80) ? DMR_SLOT2 : DMR_SLOT1;
		uint8_t uiCallType = (Buffer.data()[15] & 0x40) ? DMR_PRIVATE_CALL : DMR_GROUP_CALL;
		if ( ((uiFrameType == DMRMMDVM_FRAMETYPE_VOICE) || (uiFrameType == DMRMMDVM_FRAMETYPE_VOICESYNC)) &&
				(uiCallType == DMR_GROUP_CALL) )
		{
			// crack DMR header
			//uint8_t uiSeqId = Buffer.data()[4];
			uint32_t uiDstId = MAKEDWORD(MAKEWORD(Buffer.data()[10],Buffer.data()[9]),MAKEWORD(Buffer.data()[8],0));
			uint16_t uiStreamId = DmrdStreamId(Buffer, uiSlot);

			auto stream = GetStream(uiStreamId, &Ip);
			auto pending = m_PendingCalls.find(uiStreamId);
			if ( pending != m_PendingCalls.end() && !(pending->second.ip == Ip) )
				pending = m_PendingCalls.end();
			if ( !stream && pending == m_PendingCalls.end() )
			{
				// rate-limit: only log once per stream ID
				static uint16_t lastLateEntryId = 0;
				if (uiStreamId != lastLateEntryId)
				{
					lastLateEntryId = uiStreamId;
					std::cout << "MMDVM: late entry voice frame, stream " << CUtils::Hex(uiStreamId, false) << " on TS" << (int)uiSlot << " from " << Ip << std::endl;
				}
				uint8_t cmd;

				// the module of the TG, as for a header (a group call: only those come here)
				const char dstModule = CallTGToModule(uiDstId);

				// link/unlink command ?
				if ( uiDstId == 4000 )
				{
					cmd = CMD_UNLINK;
				}
				else if ( dstModule != ' ' )
				{
					cmd = CMD_LINK;
				}
				else
				{
					cmd = CMD_NONE;
				}

				// build DVHeader
				header = CrackHeader(Buffer, uiStreamId, dstModule);

				if ( g_GateKeeper.MayTransmit(header->GetMyCallsign(), Ip, EProtocol::dmrmmdvm) )
				{
					// handle it
					OnDvHeaderPacketIn(header, Ip, cmd, uiCallType, uiSlot, uiDstId);
				}
			}

			const bool zero = CrackVoiceBurst(Buffer, uiStreamId, frames);

			// a call that waits for its first voice: three frames of zero bytes
			// are none, anything else opens its stream (the late entry above
			// may have just made it wait)
			pending = m_PendingCalls.find(uiStreamId);
			if ( !stream && pending != m_PendingCalls.end() && pending->second.ip == Ip )
			{
				if ( zero )
				{
					pending->second.zeroFrames += 3;
					pending->second.lastPacket.start();
					for ( auto &f : frames )
						f.reset();
					return true;
				}
				OpenPendingCall(uiStreamId);
			}

			// check
			if (frames[0] && frames[1] && frames[2])
				return true;
		}
	}
	return false;
}

////////////////////////////////////////////////////////////////////////////////////////
// packet encoding helpers

void CDmrmmdvmProtocol::EncodeKeepAlivePacket(CBuffer *Buffer, std::shared_ptr<CClient>Client)
{
	uint8_t tag[] = { 'M','S','T','P','O','N','G' };

	Buffer->Set(tag, sizeof(tag));
	// the id the hotspot logged in with, big endian as in all its packets
	const uint32_t uiRptrId = static_cast<CDmrmmdvmClient *>(Client.get())->GetRawDmrId();
	const uint8_t id[4] = { (uint8_t)(uiRptrId >> 24), (uint8_t)(uiRptrId >> 16), (uint8_t)(uiRptrId >> 8), (uint8_t)uiRptrId };
	Buffer->Append(id, 4);
}

void CDmrmmdvmProtocol::EncodeAckPacket(CBuffer *Buffer, const CCallsign &/*Callsign*/)
{
	uint8_t tag[] = { 'R','P','T','A','C','K' };

	Buffer->Set(tag, sizeof(tag));
}

void CDmrmmdvmProtocol::EncodeConnectAckPacket(CBuffer *Buffer, const CCallsign &/*Callsign*/, uint32_t AuthSeed)
{
	uint8_t tag[] = { 'R','P','T','A','C','K' };

	Buffer->Set(tag, sizeof(tag));
	Buffer->Append(AuthSeed);
}

void CDmrmmdvmProtocol::EncodeNackPacket(CBuffer *Buffer, const CCallsign &/*Callsign*/)
{
	uint8_t tag[] = { 'M','S','T','N','A','K' };

	Buffer->Set(tag, sizeof(tag));
}

void CDmrmmdvmProtocol::EncodeClosePacket(CBuffer *Buffer, std::shared_ptr<CClient>/*Client*/)
{
	uint8_t tag[] = { 'M','S','T','C','L' };

	Buffer->Set(tag, sizeof(tag));
}


////////////////////////////////////////////////////////////////////////////////////////
// DestId to Module helper

char CDmrmmdvmProtocol::DmrDstIdToModule(uint32_t tg) const
{
	// first check TG map (static + dynamic)
	char mod = m_TGMap.TGToModule(tg);
	if (mod != ' ')
		return mod;
	// fallback: legacy 4001-4026 module linking
	if (tg > 4000 && tg < 4027)
	{
		const char m = 'A' + (tg - 4001U);
		if (g_Reflector.IsValidModule(m))
			return m;
	}
	return ' ';
}

char CDmrmmdvmProtocol::CallTGToModule(uint32_t tg) const
{
	const char mod = DmrDstIdToModule(tg);
	if (mod != ' ')
		return mod;
	// a TG the server does not map: a TG booked for a link (UpdateLinkTGs)
	const auto it = m_LinkTGs.find(tg);
	return (it == m_LinkTGs.end()) ? ' ' : it->second;
}

void CDmrmmdvmProtocol::UpdateLinkTGs(void)
{
	// the TGs booked on the admin page for an MMDVMClient link (e.g. on
	// BrandMeister), as their primary TG on a module open to MMDVM: a hotspot
	// keying up on one links that module. Not a secondary TG (RX only, a call
	// there would go out to the network on another TG), not the links' TGs from
	// urfd.ini (TG9 of a link would pull an XLX style hotspot off its module).
	// Also while the link logs in again (after each booking). Built here, in the
	// protocol's thread, so a call takes no lock; when another thread holds the
	// protocols lock (start, admin) the previous list stays until the next try.
	// A TG two links booked on different modules is left out.
	std::unordered_map<uint32_t, char> tgs;
	std::set<uint32_t> ambiguous;
	auto &protocols = g_Reflector.GetProtocols();
	if (!protocols.TryLock())
		return;
	for (auto *cli : protocols.MmdvmClients())
	{
		for (const auto &m : cli->GetTGMap().GetAllMappings())
		{
			if (m.is_static || !m.is_primary || m.tg == 4000 || !g_Reflector.IsValidModule(m.module) || !g_Reflector.IsModuleOpenTo(m.module, EProtocol::dmrmmdvm))
				continue;
			auto ins = tgs.emplace(m.tg, m.module);
			if (!ins.second && ins.first->second != m.module)
				ambiguous.insert(m.tg);
		}
	}
	protocols.Unlock();
	for (uint32_t tg : ambiguous)
	{
		tgs.erase(tg);
		if (m_LinkTGsAmbiguous.find(tg) == m_LinkTGsAmbiguous.end())
			std::cout << "MMDVM: TG" << tg << " is booked on different modules by two MMDVMClient links, hotspots keying up on it are not linked by it" << std::endl;
	}
	m_LinkTGsAmbiguous.swap(ambiguous);
	m_LinkTGs.swap(tgs);
}

uint32_t CDmrmmdvmProtocol::ModuleToDmrDestId(char m) const
{
	uint32_t tg = m_TGMap.ModuleToTG(m);
	if (tg != 0)
		return tg;
	// fallback: legacy
	return (uint32_t)(m - 'A') + 4001;
}

uint32_t CDmrmmdvmProtocol::GetClientTGForModule(const CDmrmmdvmClient *client, char mod, uint8_t slot) const
{
	const uint32_t tg = client->GetSlotTG(slot, mod);
	return (tg != 0) ? tg : ModuleToDmrDestId(mod);  // fallback to primary TG
}

uint8_t CDmrmmdvmProtocol::TakeSlotFor(CDmrmmdvmClient *client, char mod) const
{
	if ( client->GetModuleMastered() == mod )
		return 0;
	const uint8_t slot = client->SlotOfModule(mod);
	if ( slot == 0 )
		return 0;
	// one call per slot: another module's call holds it until it has been
	// quiet for the hang time, then the next packet takes it
	const char owner = client->GetSlotOwner(slot);
	if ( owner != mod && owner != ' ' && client->GetSlotOwnerTime(slot).time() < MMDVM_SLOT_HANGTIME )
		return 0;
	client->SetSlotOwner(slot, mod);
	return slot;
}

char CDmrmmdvmProtocol::SlotActiveModule(const CDmrmmdvmClient *client, uint8_t slot) const
{
	const char owner = client->GetSlotOwner(slot);
	const auto &mods = client->GetSlotModules(slot);
	if ( owner != ' ' && client->GetSlotOwnerTime(slot).time() < MMDVM_SLOT_HANGTIME && mods.find(owner) != std::string::npos )
		return owner;
	if ( client->GetSlotDynamic(slot) != ' ' )
		return client->GetSlotDynamic(slot);
	return mods.empty() ? ' ' : mods[0];
}

void CDmrmmdvmProtocol::ApplyOptions(CDmrmmdvmClient *client, const std::string &options)
{
	// TS1=26363;TS2=262,2625 (also BrandMeister's TS1_1=..;TS1_2=..); other keys
	// (FreeDMR's DIAL, VOICE, ...) are not ours
	const auto isSpace = [](unsigned char c) { return std::isspace(c) != 0; };
	const auto isDigit = [](unsigned char c) { return std::isdigit(c) != 0; };
	std::vector<std::pair<char, uint32_t>> statics[2];
	std::string text = options.substr(0, options.find('\0'));
	std::stringstream items(text);
	std::string item;
	while ( std::getline(items, item, ';') )
	{
		const auto eq = item.find('=');
		if ( eq == std::string::npos )
			continue;
		std::string key = item.substr(0, eq);
		key.erase(std::remove_if(key.begin(), key.end(), isSpace), key.end());
		std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return (char)std::toupper(c); });
		uint8_t slot = 0;
		if ( key == "TS1" || key.rfind("TS1_", 0) == 0 )
			slot = 1;
		else if ( key == "TS2" || key.rfind("TS2_", 0) == 0 )
			slot = 2;
		else
			continue;
		std::stringstream tgs(item.substr(eq + 1));
		std::string word;
		while ( std::getline(tgs, word, ',') )
		{
			word.erase(std::remove_if(word.begin(), word.end(), isSpace), word.end());
			if ( word.empty() || word.size() > 8 || !std::all_of(word.begin(), word.end(), isDigit) )
			{
				if ( !word.empty() )
					std::cout << "MMDVM: " << client->GetCallsign() << " option TS" << (int)slot << "=" << word << " is no TG, ignored" << std::endl;
				continue;
			}
			const uint32_t tg = (uint32_t)std::stoul(word);
			if ( tg == 0 )
				continue;
			const char m = DmrDstIdToModule(tg);
			if ( m == ' ' )
			{
				std::cout << "MMDVM: " << client->GetCallsign() << " option TS" << (int)slot << " TG" << tg << " maps to no module, ignored" << std::endl;
				continue;
			}
			if ( !g_Reflector.IsValidModule(m) )
			{
				std::cout << "MMDVM: " << client->GetCallsign() << " option TS" << (int)slot << " TG" << tg << ": module " << m << " does not exist, ignored" << std::endl;
				continue;
			}
			if ( !g_Reflector.MayLinkModule(m, EProtocol::dmrmmdvm) )
				continue;	// logs the refusal
			bool taken = false;
			for ( const auto &list : statics )
				for ( const auto &e : list )
					taken = taken || (e.first == m);
			if ( taken )
			{
				std::cout << "MMDVM: " << client->GetCallsign() << " option TS" << (int)slot << " TG" << tg << ": module " << m << " is static already, ignored" << std::endl;
				continue;
			}
			statics[slot - 1].emplace_back(m, tg);
		}
	}

	bool changed = false;
	for ( uint8_t s = 1; s <= 2; s++ )
	{
		// unchanged: the same modules on the same TGs (a TG changed by a key-up
		// on an unmapped TG comes back)
		std::string mods;
		bool sameTGs = true;
		for ( const auto &e : statics[s - 1] )
		{
			mods += e.first;
			sameTGs = sameTGs && (client->GetSlotTG(s, e.first) == e.second);
		}
		if ( mods == client->GetSlotStatics(s) && sameTGs )
			continue;
		client->SetSlotStatics(s, statics[s - 1]);
		changed = true;
		std::cout << "MMDVM: " << client->GetCallsign() << " TS" << (int)s << " static";
		if ( statics[s - 1].empty() )
			std::cout << ": none";
		for ( const auto &e : statics[s - 1] )
			std::cout << " " << e.first << " (TG" << e.second << ")";
		std::cout << std::endl;
	}
	if ( changed )
		NotifyNodeUpdated(*client);
}

uint32_t CDmrmmdvmProtocol::SlotTGForLink(uint32_t tg, uint8_t callType) const
{
	// a module linked with a legacy XLX private call 4001-4026 is served on TG9,
	// as xlxd does; DMRGateway's XLX network takes nothing else. A group call
	// to 4001-4026 keeps its TG.
	if (callType == DMR_PRIVATE_CALL && tg > 4000 && tg < 4027 && m_TGMap.TGToModule(tg) == ' ')
		return 9;
	return tg;
}

////////////////////////////////////////////////////////////////////////////////////////
// auth helpers

// a salt belongs to the DMR ID and the address that asked for it, so that
// nobody can replace the salt of someone else's login
std::string CDmrmmdvmProtocol::PendingAuthKey(uint32_t rawDmrId, const CIp &Ip)
{
	return std::to_string(rawDmrId) + "@" + Ip.GetAddress() + ":" + std::to_string(Ip.GetPort());
}

// a program is asked for the password already when the login begins
void CDmrmmdvmProtocol::PrefetchPassword(uint32_t baseId)
{
	{
		std::lock_guard<std::mutex> lock(m_PasswordMutex);
		if (m_Passwords.count(baseId))
			return;
	}
	g_Credentials.Prefetch(ECredService::mmdvm, std::to_string(baseId));
}

bool CDmrmmdvmProtocol::VerifyAuthHash(uint32_t rawDmrId, const CIp &Ip, const uint8_t *clientHash, CDmrmmdvmClient::ELogin &login, bool &unchecked)
{
	// find the pending auth salt for this DMR ID and address
	auto it = m_PendingAuth.find(PendingAuthKey(rawDmrId, Ip));
	if (it == m_PendingAuth.end())
	{
		if (RejectLog("MMDVM: failed logins (no pending auth)", Ip.GetAddress()))
			std::cerr << "MMDVM: auth failed for DMR ID " << rawDmrId << " - no pending auth" << std::endl;
		return false;
	}
	uint32_t salt = it->second.salt;
	m_PendingAuth.erase(it);

	// resolve base ID and find password
	uint32_t baseId = ResolveBaseId(rawDmrId);
	std::string password;
	bool known;
	{
		std::lock_guard<std::mutex> lock(m_PasswordMutex);
		auto pit = m_Passwords.find(baseId);
		known = (pit != m_Passwords.end());
		if (known)
			password = pit->second;
	}
	if (!known)
	{
		// not in urfd.ini, maybe in the credential database
		SCredential cred;
		const auto r = g_Credentials.Lookup(ECredService::mmdvm, std::to_string(baseId), cred);
		if (CCredentialStore::EResult::found != r)
		{
			// each reason a kind of its own: a program that answers after the first try must not
			// keep the others out of the log
			unchecked = CCredentialStore::EResult::error == r;
			const std::string why = unchecked ? g_Credentials.WhyError() : "no password configured";
			if (RejectLog(("MMDVM: failed logins (" + why + ")").c_str(), Ip.GetAddress()))
				std::cerr << "MMDVM: auth failed for DMR ID " << rawDmrId << " (base " << baseId << ") - " << why << std::endl;
			return false;
		}
		password = cred.password;
	}

	// empty password = DMR ID is whitelisted, accept any hash
	login = password.empty() ? CDmrmmdvmClient::ELogin::shared : CDmrmmdvmClient::ELogin::own;
	if (password.empty())
		return true;

	// compute expected hash: SHA256(salt_bytes + password_bytes)
	// salt was sent via Buffer::Append(uint32_t) which uses native byte order (memcpy)
	// the client reads the 4 raw bytes and hashes them — so we must use the same byte order
	uint8_t saltBytes[4];
	memcpy(saltBytes, &salt, 4);  // native byte order, matches what was sent in RPTACK

	std::vector<uint8_t> input;
	input.insert(input.end(), saltBytes, saltBytes + 4);
	input.insert(input.end(), password.begin(), password.end());

	uint8_t expectedHash[32];
	CSHA256 sha256;
	sha256.buffer(input.data(), input.size(), expectedHash);

	// the client sends 32 bytes of hash at Buffer.data()[8..39]
	// constant-time comparison
	uint8_t diff = 0;
	for (int i = 0; i < 32; i++)
		diff |= clientHash[i] ^ expectedHash[i];

	return (diff == 0);
}

void CDmrmmdvmProtocol::CleanupPendingAuth()
{
	auto now = std::chrono::steady_clock::now();
	for (auto it = m_PendingAuth.begin(); it != m_PendingAuth.end(); )
	{
		if (std::chrono::duration_cast<std::chrono::seconds>(now - it->second.created).count() > MMDVM_AUTH_TIMEOUT)
			it = m_PendingAuth.erase(it);
		else
			++it;
	}
}

////////////////////////////////////////////////////////////////////////////////////////
// user management

CCredentialStore::EResult CDmrmmdvmProtocol::CheckPassword(uint32_t baseId, const std::string &password)
{
	SCredential cred;
	auto result = CCredentialStore::EResult::notfound;
	{
		std::lock_guard<std::mutex> lock(m_PasswordMutex);
		const auto it = m_Passwords.find(baseId);
		if (it != m_Passwords.end())
		{
			cred.password = it->second;
			result = CCredentialStore::EResult::found;
		}
	}
	if (CCredentialStore::EResult::notfound == result)
		result = g_Credentials.Lookup(ECredService::mmdvm, std::to_string(baseId), cred);
	if (CCredentialStore::EResult::found == result && (cred.password.empty() || !SameSecret(password, cred.password)))
		return CCredentialStore::EResult::notfound;
	return result;
}

// a user in urfd.ini stays there, a new one goes to the credential database if there is one
bool CDmrmmdvmProtocol::AddUser(uint32_t baseId, const std::string &password, bool *saved)
{
	bool inIni;
	{
		std::lock_guard<std::mutex> lock(m_PasswordMutex);
		inIni = (m_Passwords.count(baseId) > 0);
	}
	if (!inIni && g_Credentials.Enabled())
	{
		if (!g_Credentials.Store(ECredService::mmdvm, std::to_string(baseId), { password, "" }))
			return false;
		std::cout << "MMDVM: added user DMR ID " << baseId << " to the credential database" << std::endl;
		return true;
	}
	// in urfd.ini as well; one it does not take (read-only, changed meanwhile) holds until a restart
	const bool ini = IniAddUser(baseId, password);
	if (saved)
		*saved = ini;
	{
		std::lock_guard<std::mutex> lock(m_PasswordMutex);
		m_Passwords[baseId] = password;
	}
	std::cout << "MMDVM: added user DMR ID " << baseId << std::endl;
	return true;
}

bool CDmrmmdvmProtocol::AddUserByCallsign(const std::string &callsign, const std::string &password, bool *saved)
{
	// Build CCallsign outside lock — its constructor also acquires g_LDid
	UCallsign key = CCallsign(callsign).GetKey();
	g_LDid.Lock();
	uint32_t dmrid = g_LDid.FindDmrid(key);
	g_LDid.Unlock();
	if (dmrid == 0)
		return false;
	return AddUser(dmrid, password, saved);
}

// removes the user from urfd.ini and from the credential database
int CDmrmmdvmProtocol::RemoveUser(uint32_t baseId, bool *saved)
{
	bool inIni;
	{
		std::lock_guard<std::mutex> lock(m_PasswordMutex);
		inIni = m_Passwords.count(baseId) > 0;
	}
	if (inIni)
	{
		// from urfd.ini as well; one still in it (read-only, changed meanwhile) is back after a restart
		const bool ini = IniRemoveUser(baseId);
		if (saved)
			*saved = ini;
		{
			std::lock_guard<std::mutex> lock(m_PasswordMutex);
			m_Passwords.erase(baseId);
		}
		std::cout << "MMDVM: removed user DMR ID " << baseId << std::endl;
	}
	const int inDb = g_Credentials.Remove(ECredService::mmdvm, std::to_string(baseId));
	if (inDb > 0)
		std::cout << "MMDVM: removed user DMR ID " << baseId << " from the credential database" << std::endl;
	if (inDb < 0)
		return -1;	// it may still be in the database
	return (inIni || inDb > 0) ? 1 : 0;
}

int CDmrmmdvmProtocol::RemoveUserByCallsign(const std::string &callsign, bool *saved)
{
	UCallsign key = CCallsign(callsign).GetKey();
	g_LDid.Lock();
	uint32_t dmrid = g_LDid.FindDmrid(key);
	g_LDid.Unlock();
	if (dmrid == 0)
		return 0;
	return RemoveUser(dmrid, saved);
}

std::vector<CDmrmmdvmProtocol::SUserEntry> CDmrmmdvmProtocol::GetUsers() const
{
	std::vector<SUserEntry> users;
	{
		std::lock_guard<std::mutex> lock(m_PasswordMutex);
		for (const auto &[id, pw] : m_Passwords)
			users.push_back({ id, "", "ini" });
	}
	// then the database's, unless urfd.ini has them (it wins at the login)
	std::vector<std::pair<std::string, std::string>> dbUsers;
	g_Credentials.List(ECredService::mmdvm, dbUsers);
	for (const auto &u : dbUsers)
	{
		if (u.first.empty() || !std::all_of(u.first.begin(), u.first.end(), ::isdigit) || u.first.size() > 9)
			continue;
		const uint32_t id = (uint32_t)std::stoul(u.first);
		if (std::none_of(users.begin(), users.end(), [id](const SUserEntry &e) { return e.dmrid == id; }))
			users.push_back({ id, "", "db" });
	}
	for (auto &e : users)
	{
		// resolve callsign (try extended ID first, fall back to base ID)
		g_LDid.Lock();
		const UCallsign *ucs = g_LDid.FindCallsign(e.dmrid);
		if (!ucs && e.dmrid > 9999999)
			ucs = g_LDid.FindCallsign(e.dmrid / 100);
		g_LDid.Unlock();
		if (ucs)
			e.callsign = std::string(ucs->c, strnlen(ucs->c, CALLSIGN_LEN));
	}
	return users;
}

////////////////////////////////////////////////////////////////////////////////////////
// INI persistence

// a user may be in urfd.ini by callsign as well (resolved to its DMR ID when it is read)
static std::string IniCallsign(uint32_t baseId)
{
	std::string cs;
	g_LDid.Lock();
	if ( const UCallsign *u = g_LDid.FindCallsign(baseId) )
		cs.assign(u->c, sizeof(u->c));
	g_LDid.Unlock();
	cs.erase(cs.find_last_not_of(' ') + 1);
	return cs;
}

bool CDmrmmdvmProtocol::IniAddUser(uint32_t baseId, const std::string &password)
{
	return SetIniKey(g_Reflector.GetConfigPath(), "MMDVM", std::to_string(baseId), &password, IniCallsign(baseId));
}

bool CDmrmmdvmProtocol::IniRemoveUser(uint32_t baseId)
{
	return SetIniKey(g_Reflector.GetConfigPath(), "MMDVM", std::to_string(baseId), nullptr, IniCallsign(baseId));
}

////////////////////////////////////////////////////////////////////////////////////////
// RPTC config parsing

bool CDmrmmdvmProtocol::ParseConfigPacket(const CBuffer &Buffer, const CIp &Ip)
{
	if (Buffer.size() < 302) return false;

	SPeerInfo info;
	uint32_t uiRptrId = MAKEDWORD(MAKEWORD(Buffer.data()[7],Buffer.data()[6]),MAKEWORD(Buffer.data()[5],Buffer.data()[4]));
	info.dmrid = uiRptrId;

	auto extractField = [&](size_t offset, size_t len) -> std::string {
		std::string s((const char *)&Buffer.data()[offset], len);
		// trim trailing spaces and nulls
		while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) s.pop_back();
		return s;
	};

	info.callsign = extractField(8, 8);
	info.rxFreq = extractField(16, 9);
	info.txFreq = extractField(25, 9);
	info.txPower = extractField(34, 2);
	info.colorCode = extractField(36, 2);
	info.latitude = extractField(38, 8);
	info.longitude = extractField(46, 9);
	info.height = extractField(55, 3);
	info.location = extractField(58, 20);
	info.description = extractField(78, 19);
	info.slots = extractField(97, 1);
	info.url = extractField(98, 124);
	info.softwareId = extractField(222, 40);
	info.packageId = extractField(262, 40);
	info.populated = true;

	// anyone can send an RPTC, keep it only for a logged in hotspot
	const bool loggedIn = (nullptr != g_Reflector.GetClients()->FindClient(Ip, EProtocol::dmrmmdvm));
	g_Reflector.ReleaseClients();
	if (!loggedIn)
		return false;

	{
		std::lock_guard<std::mutex> lock(m_PeerInfoMutex);
		m_PeerInfoMap[Ip.GetAddress()] = info;
	}

	std::cout << "MMDVM: config from " << info.callsign << ": " << info.softwareId
	          << " @ " << info.location << " (" << info.rxFreq << "/" << info.txFreq << " Hz)" << std::endl;
	return true;
}
