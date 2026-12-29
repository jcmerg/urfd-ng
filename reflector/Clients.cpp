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


#include "Global.h"
#include "Clients.h"
#include <algorithm>
#include "Notifier.h"
#include <nlohmann/json.hpp>

////////////////////////////////////////////////////////////////////////////////////////
// constructor

CClients::CClients()
{
}

////////////////////////////////////////////////////////////////////////////////////////
// destructors

CClients::~CClients()
{
	m_Mutex.lock();
	m_Clients.clear();
	m_ByProtocol.clear();
	m_Mutex.unlock();
}

////////////////////////////////////////////////////////////////////////////////////////
// manage Clients

static void Log(const char *who, const CClient &client, const char *what)
{
	// the address of a service is none, its port the number of the login (ServiceClient.h)
	const bool service = EProtocol::service == client.GetProtocol();
	std::cout << who << client.GetCallsign();
	if (!service)
		std::cout << " at " << client.GetIp();
	std::cout << what << " with protocol " << client.GetProtocolName();
	if (service)
		std::cout << " (login " << client.GetIp().GetPort() << ")";
	if (client.GetReflectorModule() != ' ')
		std::cout << " on module " << client.GetReflectorModule();
	std::cout << std::endl;
}

void CClients::AddClient(std::shared_ptr<CClient> client)
{
	// first check if client already exists
	for ( auto it=begin(); it!=end(); it++ )
	{
		if (*client == *(*it))
			// if found, just do nothing
			// so *client keep pointing on a valid object
			// on function return
		{
			// delete new one
			return;
		}
	}

	// and append, with the modules it may listen on
	client->CheckAccess(true);
	m_Clients.push_back(client);
	m_ByProtocol[client->GetProtocol()].push_back(client);
	Log("New client ", *client, " added");

	// only real nodes: not the pseudo clients of connectors
	// and bridges (MMDVMClient, SvxReflector, USRP, ...) nor the clients of peers
	if (client->IsNode() && !client->IsLink())
		CNotifierManager::Instance().Dispatch("client_added", [&]() -> nlohmann::json { return NodeJson(*client); });
}

void CClients::RemoveClient(std::shared_ptr<CClient> client)
{
	// look for the client
	for ( auto it=begin(); it!=end(); it++ )
	{
		// compare object pointers
		if ( *it == client )
		{
			// found it !
			// here for every protocol: the private calls to it end, and where it was
			// heard is forgotten. A call of its own ends only with its stream, on its
			// protocol's thread: until then it stays, as a master does (a protocol that
			// wants it gone at once calls CProtocol::CloseStreamsOf first)
			g_Private.ClientGone(**it);
			if ( !(*it)->IsAMaster() && !(*it)->InPrivateCall() )
			{
				// remove it
				Log("Client ", **it, " removed");
				if ((*it)->IsNode() && !(*it)->IsLink())
					CNotifierManager::Instance().Dispatch("client_removed", [&]() -> nlohmann::json { return NodeJson(**it); });
				auto &same = m_ByProtocol[client->GetProtocol()];
				same.erase(std::remove(same.begin(), same.end(), client), same.end());
				m_Clients.erase(it);
				break;
			}
		}
	}
}

const std::vector<std::shared_ptr<CClient>> &CClients::OfProtocol(EProtocol protocol) const
{
	static const std::vector<std::shared_ptr<CClient>> none;
	const auto it = m_ByProtocol.find(protocol);
	return it == m_ByProtocol.end() ? none : it->second;
}

bool CClients::IsClient(std::shared_ptr<CClient> client) const
{
	for ( auto it=cbegin(); it!=cend(); it++ )
	{
		if (*it == client)
			return true;
	}
	return false;
}

////////////////////////////////////////////////////////////////////////////////////////
// find Clients

std::shared_ptr<CClient> CClients::FindClient(const CIp &Ip)
{
	// find client
	for ( auto it=begin(); it!=end(); it++ )
	{
		if ( (*it)->GetIp() == Ip )
		{
			return *it;
		}
	}

	// done
	return nullptr;
}

std::shared_ptr<CClient> CClients::FindClient(const CIp &Ip, const EProtocol Protocol)
{
	// find client
	for ( auto it=begin(); it!=end(); it++ )
	{
		if ( ((*it)->GetIp() == Ip)  && ((*it)->GetProtocol() == Protocol))
		{
			return *it;
		}
	}

	// done
	return nullptr;
}

std::shared_ptr<CClient> CClients::FindClient(const CIp &Ip, const EProtocol Protocol, const char ReflectorModule)
{
	// find client
	for ( auto it=begin(); it!=end(); it++ )
	{
		if ( ((*it)->GetIp() == Ip)  && ((*it)->GetReflectorModule() == ReflectorModule) && ((*it)->GetProtocol() == Protocol) )
		{
			return *it;
		}
	}

	// done
	return nullptr;
}

std::shared_ptr<CClient> CClients::FindClient(const CCallsign &Callsign, const CIp &Ip, const EProtocol Protocol)
{
	// find client
	for ( auto it=begin(); it!=end(); it++ )
	{
		if ( (*it)->GetCallsign().HasSameCallsign(Callsign) && ((*it)->GetIp() == Ip)  && ((*it)->GetProtocol() == Protocol) )
		{
			return *it;
		}
	}

	return nullptr;
}

std::shared_ptr<CClient> CClients::FindClient(const CCallsign &Callsign, char module, const CIp &Ip, const EProtocol Protocol)
{
	// find client
	for ( auto it=begin(); it!=end(); it++ )
	{
		if ( (*it)->GetCallsign().HasSameCallsign(Callsign) && ((*it)->GetCSModule() == module) && ((*it)->GetIp() == Ip)  && ((*it)->GetProtocol() == Protocol) )
		{
			return *it;
		}
	}

	return nullptr;
}

std::shared_ptr<CClient> CClients::FindClient(const CCallsign &Callsign, const EProtocol Protocol)
{
	// find client
	for ( auto it=begin(); it!=end(); it++ )
	{
		if ( ((*it)->GetProtocol() == Protocol) && (*it)->GetCallsign().HasSameCallsign(Callsign) )
		{
			return *it;
		}
	}

	return nullptr;
}

////////////////////////////////////////////////////////////////////////////////////////
// iterate on clients

std::shared_ptr<CClient> CClients::FindNextClient(const EProtocol Protocol, std::list<std::shared_ptr<CClient>>::iterator &it)
{
	while ( it != end() )
	{
		if ( (*it)->GetProtocol() == Protocol )
		{
			return *it++;
		}
		it++;
	}
	return nullptr;
}

std::shared_ptr<CClient> CClients::FindNextClient(const CIp &Ip, const EProtocol Protocol, std::list<std::shared_ptr<CClient>>::iterator &it)
{
	while ( it != end() )
	{
		if ( ((*it)->GetProtocol() == Protocol) && ((*it)->GetIp() == Ip) )
		{
			return *it++;
		}
		it++;
	}
	return nullptr;
}

std::shared_ptr<CClient> CClients::FindNextClient(const CCallsign &Callsign, const CIp &Ip, const EProtocol Protocol, std::list<std::shared_ptr<CClient>>::iterator &it)
{
	while ( it != end() )
	{
		if ( ((*it)->GetProtocol() == Protocol) && ((*it)->GetIp() == Ip) && (*it)->GetCallsign().HasSameCallsign(Callsign) )
		{
			return *it++;
		}
		it++;
	}
	return nullptr;
}
