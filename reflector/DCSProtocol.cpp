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
#include "DCSClient.h"
#include "DCSPeer.h"
#include "DCSProtocol.h"
#include "RejectLog.h"

////////////////////////////////////////////////////////////////////////////////////////
// operation

bool CDcsProtocol::Initialize(const char *type, const EProtocol ptype, const uint16_t port, const bool has_ipv4, const bool has_ipv6)
{
	// base class
	if (! CProtocol::Initialize(type, ptype, port, has_ipv4, has_ipv6))
		return false;

	// optional peer callsign override for DCS interlinking
	if (g_Configure.Contains(g_Keys.dcs.peercallsign))
	{
		m_PeerCallsign.SetCallsign(g_Configure.GetString(g_Keys.dcs.peercallsign), false);
		std::cout << "DCS peer callsign: " << m_PeerCallsign << std::endl;
	}
	else
	{
		m_PeerCallsign = m_ReflectorCallsign;
	}

	// update time
	m_LastKeepaliveTime.start();
	m_LastPeersLinkTime.start();

	// done
	return true;
}



////////////////////////////////////////////////////////////////////////////////////////
// task

void CDcsProtocol::Task(void)
{
	CBuffer   Buffer;
	CIp       Ip;
	CCallsign Callsign;
	char      ToLinkModule;
	std::unique_ptr<CDvHeaderPacket> Header;
	std::unique_ptr<CDvFramePacket>  Frame;

	// handle incoming packets
	if ( ReceiveDS(Buffer, Ip, WaitTime()) )
	{
		// crack the packet
		if ( IsValidDvPacket(Buffer, Header, Frame) )
		{
			// callsign muted?
			if ( g_GateKeeper.MayTransmit(Header->GetMyCallsign(), Ip, EProtocol::dcs, Header->GetRpt2Module()) )
			{
				OnDvHeaderPacketIn(Header, Ip);

				OnDvFramePacketIn(Frame, &Ip);
			}
		}
		else if ( IsValidConnectPacket(Buffer, &Callsign, &ToLinkModule) )
		{
			std::cout << "DCS connect packet for module " << ToLinkModule << " from " << Callsign << " at " << Ip << std::endl;

			// a native DCS peer of urfd.interlink: acknowledged for its modules, without a
			// client of its own (its CDcsPeer, added with its ACK to our connect, has them)
			std::string peerCs, peerModules;
			bool isPeer;
			{
				auto ilmap = g_GateKeeper.GetInterlinkMap();
				isPeer = FindInterlinkPeer(ilmap, Ip, &peerCs, &peerModules);
				g_GateKeeper.ReleaseInterlinkMap();
			}
			if ( isPeer )
			{
				if ( peerModules.find(ToLinkModule) != std::string::npos && g_Reflector.IsValidModule(ToLinkModule) )
					EncodeConnectAckPacket(Callsign, ToLinkModule, &Buffer);
				else
					EncodeConnectNackPacket(Callsign, ToLinkModule, &Buffer);
				Send(Buffer, Ip);
			}
			// callsign authorized?
			else if ( g_GateKeeper.MayLink(Callsign, Ip, EProtocol::dcs) && g_Reflector.MayLinkModule(ToLinkModule, EProtocol::dcs) )
			{
				// valid module ?
				if ( g_Reflector.MayLinkModule(ToLinkModule, EProtocol::dcs) )
				{
					// acknowledge the request
					EncodeConnectAckPacket(Callsign, ToLinkModule, &Buffer);
					Send(Buffer, Ip);

					// create the client and append
					g_Reflector.GetClients()->AddClient(std::make_shared<CDcsClient>(Callsign, Ip, ToLinkModule));
					g_Reflector.ReleaseClients();
				}
				else
				{
					std::cout << "DCS node " << Callsign << " connect attempt on non-existing module" << std::endl;

					// deny the request
					EncodeConnectNackPacket(Callsign, ToLinkModule, &Buffer);
					Send(Buffer, Ip);
				}
			}
			else
			{
				// deny the request
				EncodeConnectNackPacket(Callsign, ToLinkModule, &Buffer);
				Send(Buffer, Ip);
			}

		}
		else if ( IsValidDisconnectPacket(Buffer, &Callsign) )
		{
			std::cout << "DCS disconnect packet from " << Callsign << " at " << Ip << std::endl;

			// a DCS peer's: the peer goes, with its clients (it links again, HandlePeerLinks)
			CPeers *peers = g_Reflector.GetPeers();
			std::shared_ptr<CPeer>peer = peers->FindPeer(Ip, EProtocol::dcs);
			if ( peer != nullptr )
				peers->RemovePeer(peer);
			g_Reflector.ReleasePeers();

			if ( peer == nullptr )
			{
				// find client
				CClients *clients = g_Reflector.GetClients();
				std::shared_ptr<CClient>client = clients->FindClient(Ip, EProtocol::dcs);
				if ( client != nullptr )
				{
					// remove it
					clients->RemoveClient(client);
					// and acknowledge the disconnect
					EncodeConnectNackPacket(Callsign, ' ', &Buffer);
					Send(Buffer, Ip);
				}
				g_Reflector.ReleaseClients();
			}
		}
		else if ( IsValidConnectAckPacket(Buffer, &Callsign, &ToLinkModule) )
		{
			// the ACK names us (the asking side): the peer is the one of urfd.interlink at its address
			auto ilmap = g_GateKeeper.GetInterlinkMap();
			std::string peerCs, peerModules;
			if ( FindInterlinkPeer(ilmap, Ip, &peerCs, &peerModules) )
			{
				std::cout << "DCS ACK for module " << ToLinkModule << " from DCS peer " << peerCs << " at " << Ip << std::endl;
				const CCallsign peerCallsign(peerCs);
				CPeers *peers = g_Reflector.GetPeers();
				if ( peers->FindPeer(peerCallsign, Ip, EProtocol::dcs) == nullptr )
					peers->AddPeer(std::make_shared<CDcsPeer>(peerCallsign, Ip, peerModules.c_str(), CVersion(0, 0, 0)));
				g_Reflector.ReleasePeers();
			}
			g_GateKeeper.ReleaseInterlinkMap();
		}
		else if ( IsValidConnectNackPacket(Buffer, &Callsign, &ToLinkModule) )
		{
			std::cout << "DCS NAK from " << Callsign << " at " << Ip << std::endl;
		}
		else if ( IsValidKeepAlivePacket(Buffer, &Callsign) )
		{
			//std::cout << "DCS keepalive packet from " << Callsign << " at " << Ip << std::endl;

			// find all clients with that callsign & ip and keep them alive
			CClients *clients = g_Reflector.GetClients();
			auto it = clients->begin();
			std::shared_ptr<CClient>client = nullptr;
			while ( (client = clients->FindNextClient(Callsign, Ip, EProtocol::dcs, it)) != nullptr )
			{
				client->Alive();
			}
			g_Reflector.ReleaseClients();

			// also keep peers alive
			CPeers *peers = g_Reflector.GetPeers();
			std::shared_ptr<CPeer>peer = peers->FindPeer(Ip, EProtocol::dcs);
			if ( peer != nullptr )
			{
				peer->Alive();
			}
			g_Reflector.ReleasePeers();
		}
		else if ( IsIgnorePacket(Buffer) )
		{
			// valid but ignore packet
			//std::cout << "DCS ignored packet from " << Ip << std::endl;
		}
		else if ( (Buffer.size() == 519) && IsLetter(Buffer.data()[9]) )
		{
			// a link request with an invalid callsign: refused, so the gateway does not retry forever
			if (RejectLog("DCS: invalid callsigns", Ip.GetAddress()))
				std::cout << "DCS connect packet with an invalid callsign from " << Ip << std::endl;
			Callsign.SetCallsign(Buffer.data(), 8);
			Callsign.SetCSModule(Buffer.data()[8]);
			EncodeConnectNackPacket(Callsign, Buffer.data()[9], &Buffer);
			Send(Buffer, Ip);
		}
		else
		{
#ifdef DEBUG
			// scanners send anything (SIP, DNS, ...): the first of an address each hour
			if (RejectLog("DCS: unknown packets", Ip.GetAddress()))
			{
				std::string title("Unknown DCS packet from ");
				title += Ip.GetAddress();
				Buffer.Dump(title);
			}
#endif
		}
	}

	// handle end of streaming timeout
	CheckStreamsTimeout();

	// handle queue from reflector
	HandleQueue();

	// keep client alive
	if ( m_LastKeepaliveTime.time() > DCS_KEEPALIVE_PERIOD )
	{
		//
		HandleKeepalives();

		// update time
		m_LastKeepaliveTime.start();
	}

	// peer connections
	if ( m_LastPeersLinkTime.time() > DCS_RECONNECT_PERIOD )
	{
		HandlePeerLinks();
		m_LastPeersLinkTime.start();
	}
}

////////////////////////////////////////////////////////////////////////////////////////
// streams helpers

void CDcsProtocol::OnDvHeaderPacketIn(std::unique_ptr<CDvHeaderPacket> &Header, const CIp &Ip)
{
	// find the stream
	auto stream = GetStream(Header->GetStreamId(), &Ip);
	// a repeated header of its own stream: nothing to do (it does not keep the
	// stream alive, the voice does)
	if ( !stream )
	{
		// no stream open yet, open a new one
		CCallsign my(Header->GetMyCallsign());
		CCallsign rpt1(Header->GetRpt1Callsign());
		CCallsign rpt2(Header->GetRpt2Callsign());

		// find this client (regular or peer): a peer has one per module, the one of the
		// header's module first
		CClients *clients = g_Reflector.GetClients();
		std::shared_ptr<CClient>client = clients->FindClient(Ip, EProtocol::dcs, Header->GetRpt2Module());
		if ( !client )
			client = clients->FindClient(Ip, EProtocol::dcs);
		if ( client )
		{
			// get client callsign
			rpt1 = client->GetCallsign();
			// and try to open the stream
			if ( (stream = g_Reflector.OpenStream(Header, client)) != nullptr )
			{
				// keep the handle
				m_Streams[stream->GetStreamId()] = stream;
			}
		}
		// release
		g_Reflector.ReleaseClients();

		// update last heard
		if ( stream || g_Reflector.ShowsHeard(rpt2.GetCSModule(), client) )
		{
			g_Reflector.GetUsers()->Hearing(my, rpt1, rpt2, "DCS");
			g_Reflector.ReleaseUsers();
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////
// queue helper

void CDcsProtocol::HandleQueue(void)
{
	while (! m_Queue.IsEmpty())
	{
		// get the packet
		auto packet = m_Queue.Pop();

		// get our sender's id
		const auto module = packet->GetPacketModule();

		// check if it's header and update cache
		if ( packet->IsDvHeader() )
		{
			// this relies on queue feeder setting valid module id
			// m_StreamsCache[module] will be created if it doesn't exist
			m_StreamsCache[module].m_dvHeader = CDvHeaderPacket((const CDvHeaderPacket &)*packet.get());
			m_StreamsCache[module].m_iSeqCounter = 0;
		}
		else
		{
			// encode it
			CBuffer buffer;
			if ( packet->IsLastPacket() )
			{
				EncodeLastDCSPacket(m_StreamsCache[module].m_dvHeader, (const CDvFramePacket &)*packet.get(), m_StreamsCache[module].m_iSeqCounter++, &buffer);
			}
			else if ( packet->IsDvFrame() )
			{
				EncodeDCSPacket(m_StreamsCache[module].m_dvHeader, (const CDvFramePacket &)*packet.get(), m_StreamsCache[module].m_iSeqCounter++, &buffer);
			}

			// send it
			if ( buffer.size() > 0 )
			{
				// and push it to all our clients linked to the module and who are not streaming in
				CClients *clients = g_Reflector.GetClients();
				auto it = clients->begin();
				std::shared_ptr<CClient>client = nullptr;
				while ( (client = clients->FindNextClient(EProtocol::dcs, it)) != nullptr )
				{
					// is this client busy ?
					if ( !client->IsAMaster() && (client->GetReflectorModule() == module) )
					{
						// no, send the packet
						Send(buffer, client->GetIp());

					}
				}
				g_Reflector.ReleaseClients();
			}
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////
// keepalive helpers

void CDcsProtocol::HandleKeepalives(void)
{
	// DCS protocol sends and monitors keepalives packets
	// event if the client is currently streaming
	// so, send keepalives to all
	CBuffer keepalive1;
	EncodeKeepAlivePacket(&keepalive1);

	// iterate on clients
	CClients *clients = g_Reflector.GetClients();
	auto it = clients->begin();
	std::shared_ptr<CClient>client = nullptr;
	while ( (client = clients->FindNextClient(EProtocol::dcs, it)) != nullptr )
	{
		// a peer's clients: its keepalive and its timeout below
		if ( client->IsPeer() )
			continue;

		// encode client's specific keepalive packet
		CBuffer keepalive2;
		EncodeKeepAlivePacket(&keepalive2, client);

		// send keepalive
		Send(keepalive1, client->GetIp());
		Send(keepalive2, client->GetIp());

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
			EncodeDisconnectPacket(&disconnect, client);
			Send(disconnect, client->GetIp());

			// remove it
			std::cout << "DCS client " << client->GetCallsign() << " keepalive timeout" << std::endl;
			clients->RemoveClient(client);
		}

	}
	g_Reflector.ReleaseClients();

	// iterate on peers
	// under the callsign the peer knows us by ([DCS] Callsign): it keeps its clients
	// of us alive by that
	CBuffer peerkeepalive;
	peerkeepalive.Set((const char *)m_PeerCallsign);

	CPeers *peers = g_Reflector.GetPeers();
	auto pit = peers->begin();
	std::shared_ptr<CPeer>peer = nullptr;
	while ( (peer = peers->FindNextPeer(EProtocol::dcs, pit)) != nullptr )
	{
		Send(peerkeepalive, peer->GetIp());

		if ( peer->IsAMaster() )
		{
			peer->Alive();
		}
		else if ( !peer->IsAlive() )
		{
			CBuffer disconnect;
			EncodePeerDisconnectPacket(&disconnect);
			Send(disconnect, peer->GetIp());

			std::cout << "DCS peer " << peer->GetCallsign() << " keepalive timeout" << std::endl;
			peers->RemovePeer(peer);
		}
	}
	g_Reflector.ReleasePeers();
}

////////////////////////////////////////////////////////////////////////////////////////
// Peers helpers

bool CDcsProtocol::FindInterlinkPeer(CInterlinkMap *ilmap, const CIp &Ip, std::string *cs, std::string *modules) const
{
	const std::string address(Ip.GetAddress());
	for ( auto it=ilmap->begin(); it!=ilmap->end(); it++ )
	{
		if ( (0 == it->first.compare(0, 3, "DCS")) && (it->second.GetProtocol() == "DCS") && (address == it->second.GetIp().GetAddress()) )
		{
			*cs = it->first;
			*modules = it->second.GetModules();
			return true;
		}
	}
	return false;
}

void CDcsProtocol::HandlePeerLinks(void)
{
	CBuffer buffer;

	auto ilmap = g_GateKeeper.GetInterlinkMap();
	CPeers *peers = g_Reflector.GetPeers();

	// disconnect peers no longer in interlink map
	auto pit = peers->begin();
	std::shared_ptr<CPeer>peer = nullptr;
	while ( nullptr != (peer = peers->FindNextPeer(EProtocol::dcs, pit)) )
	{
		if ( nullptr == ilmap->FindMapItem(peer->GetCallsign().GetBase()) )
		{
			EncodePeerDisconnectPacket(&buffer);
			Send(buffer, peer->GetIp());
			std::cout << "Sending disconnect packet to DCS peer " << peer->GetCallsign() << std::endl;
			peers->RemovePeer(peer);
		}
	}

	// connect peers from interlink map (DCS entries on DCS port only)
	for ( auto it=ilmap->begin(); it!=ilmap->end(); it++ )
	{
		const auto cs = it->first;
		if ( (0 == cs.substr(0, 3).compare("DCS")) && (it->second.GetProtocol() == "DCS") && (nullptr==peers->FindPeer(CCallsign(cs), EProtocol::dcs)) )
		{
			const std::string &modules = it->second.GetModules();
			for ( char mod : modules )
			{
				if ( g_Reflector.IsValidModule(mod) )
				{
					EncodeConnectPacket(&buffer, mod);
					Send(buffer, it->second.GetIp());
					std::cout << "Sending DCS connect packet to DCS peer " << cs << " @ " << it->second.GetIp() << " for module " << mod << std::endl;
				}
			}
		}
	}

	g_Reflector.ReleasePeers();
	g_GateKeeper.ReleaseInterlinkMap();
}

////////////////////////////////////////////////////////////////////////////////////////
// packet decoding helpers

bool CDcsProtocol::IsValidConnectPacket(const CBuffer &Buffer, CCallsign *callsign, char *reflectormodule)
{
	bool valid = false;
	if ( Buffer.size() == 519 )
	{
		callsign->SetCallsign(Buffer.data(), 8);
		callsign->SetCSModule(Buffer.data()[8]);
		*reflectormodule = Buffer.data()[9];
		valid = (callsign->IsValid() && IsLetter(*reflectormodule));
	}
	return valid;
}

bool CDcsProtocol::IsValidDisconnectPacket(const CBuffer &Buffer, CCallsign *callsign)
{
	bool valid = false;
	if ((Buffer.size() == 11) && (Buffer.data()[9] == ' '))
	{
		callsign->SetCallsign(Buffer.data(), 8);
		callsign->SetCSModule(Buffer.data()[8]);
		valid = callsign->IsValid();
	}
	else if ((Buffer.size() == 19) && ((Buffer.data()[9] == ' ') || (Buffer.data()[9] == 0x00)))
	{
		callsign->SetCallsign(Buffer.data(), 8);
		callsign->SetCSModule(Buffer.data()[8]);
		valid = callsign->IsValid();
	}
	return valid;
}

bool CDcsProtocol::IsValidKeepAlivePacket(const CBuffer &Buffer, CCallsign *callsign)
{
	bool valid = false;
	if ( (Buffer.size() == 9) || (Buffer.size() == 15) || (Buffer.size() == 17) || (Buffer.size() == 22) )
	{
		callsign->SetCallsign(Buffer.data(), 8);
		valid = callsign->IsValid();
	}
	return valid;
}

bool CDcsProtocol::IsValidConnectAckPacket(const CBuffer &Buffer, CCallsign *callsign, char *reflectormodule)
{
	bool valid = false;
	// callsign (7), ' ', module, reflector module, "ACK\0" (EncodeConnectAckPacket)
	if ( (Buffer.size() == 14) && (0 == Buffer.Compare((uint8_t *)"ACK", 10, 3)) )
	{
		callsign->SetCallsign(Buffer.data(), 8);
		*reflectormodule = Buffer.data()[9];
		valid = callsign->IsValid();
	}
	return valid;
}

bool CDcsProtocol::IsValidConnectNackPacket(const CBuffer &Buffer, CCallsign *callsign, char *reflectormodule)
{
	bool valid = false;
	if ( (Buffer.size() == 14) && (0 == Buffer.Compare((uint8_t *)"NAK", 10, 3)) )
	{
		callsign->SetCallsign(Buffer.data(), 8);
		*reflectormodule = Buffer.data()[9];
		valid = callsign->IsValid();
	}
	return valid;
}

bool CDcsProtocol::IsValidDvPacket(const CBuffer &Buffer, std::unique_ptr<CDvHeaderPacket> &header, std::unique_ptr<CDvFramePacket> &frame)
{
	uint8_t tag[] = { '0','0','0','1' };

	if ( (Buffer.size() >= 100) && (Buffer.Compare(tag, sizeof(tag)) == 0) )
	{
		// get the header
		header = std::unique_ptr<CDvHeaderPacket>(new CDvHeaderPacket((struct dstar_header *)&(Buffer.data()[4]), ReadU16(Buffer.data() + 43), 0x80));

		// get the frame
		frame = std::unique_ptr<CDvFramePacket>(new CDvFramePacket((SDStarFrame *)&(Buffer.data()[46]), ReadU16(Buffer.data() + 43), Buffer.data()[45]));

		// check validity of packets
		if ( header && header->IsValid() && frame && frame->IsValid() )
			return true;
	}
	return false;
}

bool CDcsProtocol::IsIgnorePacket(const CBuffer &Buffer)
{
	uint8_t tag[] = { 0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00, };

	// 15-byte all-zeros packet
	if ( Buffer.size() == 15 && Buffer.Compare(tag, sizeof(tag)) == 0 )
		return true;

	// 35-byte "EEEE" status packet (ircDDBGateway sends these)
	if ( Buffer.size() == 35 && Buffer.data()[0] == 'E' && Buffer.data()[1] == 'E' &&
	     Buffer.data()[2] == 'E' && Buffer.data()[3] == 'E' )
		return true;

	return false;
}


////////////////////////////////////////////////////////////////////////////////////////
// packet encoding helpers

void CDcsProtocol::EncodeKeepAlivePacket(CBuffer *Buffer)
{
	Buffer->Set(GetReflectorCallsign());
}

void CDcsProtocol::EncodeKeepAlivePacket(CBuffer *Buffer, std::shared_ptr<CClient>Client)
{
	uint8_t tag[] = { 0x0A,0x00,0x20,0x20 };

	Buffer->Set((uint8_t *)(const char *)GetReflectorCallsign(), CALLSIGN_LEN-1);
	Buffer->Append((uint8_t)Client->GetReflectorModule());
	Buffer->Append((uint8_t)' ');
	Buffer->Append((uint8_t *)(const char *)Client->GetCallsign(), CALLSIGN_LEN-1);
	Buffer->Append((uint8_t)Client->GetCSModule());
	Buffer->Append((uint8_t)Client->GetCSModule());
	Buffer->Append(tag, sizeof(tag));
}

void CDcsProtocol::EncodeConnectAckPacket(const CCallsign &Callsign, char ReflectorModule, CBuffer *Buffer)
{
	uint8_t tag[] = { 'A','C','K',0x00 };
	uint8_t cs[CALLSIGN_LEN];

	Callsign.GetCallsign(cs);
	Buffer->Set(cs, CALLSIGN_LEN-1);
	Buffer->Append((uint8_t)' ');
	Buffer->Append((uint8_t)Callsign.GetCSModule());
	Buffer->Append((uint8_t)ReflectorModule);
	Buffer->Append(tag, sizeof(tag));
}

void CDcsProtocol::EncodeConnectNackPacket(const CCallsign &Callsign, char ReflectorModule, CBuffer *Buffer)
{
	uint8_t tag[] = { 'N','A','K',0x00 };
	uint8_t cs[CALLSIGN_LEN];

	Callsign.GetCallsign(cs);
	Buffer->Set(cs, CALLSIGN_LEN-1);
	Buffer->Append((uint8_t)' ');
	Buffer->Append((uint8_t)Callsign.GetCSModule());
	Buffer->Append((uint8_t)ReflectorModule);
	Buffer->Append(tag, sizeof(tag));
}

void CDcsProtocol::EncodeConnectPacket(CBuffer *Buffer, char reflectormodule)
{
	uint8_t cs[CALLSIGN_LEN];
	m_PeerCallsign.GetCallsign(cs);
	// as a gateway links: callsign (7) and its module, the module, the reflector
	// module, the rest of the 519 bytes (IsValidConnectPacket); it was one short
	// and not taken
	Buffer->Set(cs, CALLSIGN_LEN-1);
	Buffer->Append((uint8_t)reflectormodule);
	Buffer->Append((uint8_t)reflectormodule);
	Buffer->Append((uint8_t)reflectormodule);
	Buffer->Append((uint8_t)0x00, 509);
}

void CDcsProtocol::EncodePeerDisconnectPacket(CBuffer *Buffer)
{
	uint8_t cs[CALLSIGN_LEN];
	m_PeerCallsign.GetCallsign(cs);
	Buffer->Set(cs, CALLSIGN_LEN-1);
	Buffer->Append((uint8_t)' ');
	Buffer->Append((uint8_t)' ');
	Buffer->Append((uint8_t)0x00);
}

void CDcsProtocol::EncodeDisconnectPacket(CBuffer *Buffer, std::shared_ptr<CClient>Client)
{
	Buffer->Set((uint8_t *)(const char *)Client->GetCallsign(), CALLSIGN_LEN-1);
	Buffer->Append((uint8_t)' ');
	Buffer->Append((uint8_t)Client->GetCSModule());
	Buffer->Append((uint8_t)0x00);
	Buffer->Append((uint8_t *)(const char *)GetReflectorCallsign(), CALLSIGN_LEN-1);
	Buffer->Append((uint8_t)' ');
	Buffer->Append((uint8_t)0x00);
}

void CDcsProtocol::EncodeDCSPacket(const CDvHeaderPacket &Header, const CDvFramePacket &DvFrame, uint32_t iSeq, CBuffer *Buffer) const
{
	uint8_t tag[] = { '0','0','0','1' };
	struct dstar_header DstarHeader;

	Header.ConvertToDstarStruct(&DstarHeader);

	Buffer->Set(tag, sizeof(tag));
	Buffer->Append((uint8_t *)&DstarHeader, sizeof(struct dstar_header) - sizeof(uint16_t));
	Buffer->Append(DvFrame.GetStreamId());
	Buffer->Append((uint8_t)(DvFrame.GetPacketId() % 21));
	Buffer->Append((uint8_t *)DvFrame.GetCodecData(ECodecType::dstar), 9);
	Buffer->Append((uint8_t *)DvFrame.GetDvData(), 3);
	Buffer->Append((uint8_t)((iSeq >> 0) & 0xFF));
	Buffer->Append((uint8_t)((iSeq >> 8) & 0xFF));
	Buffer->Append((uint8_t)((iSeq >> 16) & 0xFF));
	Buffer->Append((uint8_t)0x01);
	Buffer->Append((uint8_t)0x00, 38);
}

void CDcsProtocol::EncodeLastDCSPacket(const CDvHeaderPacket &Header, const CDvFramePacket &DvFrame, uint32_t iSeq, CBuffer *Buffer) const
{
	EncodeDCSPacket(Header, DvFrame, iSeq, Buffer);
	(Buffer->data())[45] |= 0x40;
}
