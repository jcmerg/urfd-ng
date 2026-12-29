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


#include "DExtraProtocol.h"
#include "DPlusProtocol.h"
#include "DCSProtocol.h"
#include "URFProtocol.h"
#include "DMRPlusProtocol.h"
#include "DMRMMDVMProtocol.h"
#include "YSFProtocol.h"
#include "M17Protocol.h"
#include "XLXPeerProtocol.h"
#include "MMDVMClientProtocol.h"
#include "MmdvmClientConfig.h"
#include "OpenBridgeProtocol.h"
#include "P25Protocol.h"
#include "NXDNProtocol.h"
#include "USRPProtocol.h"
#include "SvxReflectorProtocol.h"
#include "SvxProtocol.h"
#include "Plugins.h"
#include "DCSClientProtocol.h"
#include "DExtraClientProtocol.h"
#include "DPlusClientProtocol.h"
#include "YSFClientProtocol.h"
#include "G3Protocol.h"
#include "ServiceProtocol.h"
#include "Protocols.h"
#include "Global.h"

////////////////////////////////////////////////////////////////////////////////////////
// destructor

CProtocols::~CProtocols()
{
	Close();
}

////////////////////////////////////////////////////////////////////////////////////////
// initialization

// Helper: check if protocol is enabled (defaults to true if key not set)
#define IS_PROTO_ENABLED(key) (!g_Configure.Contains(key) || g_Configure.GetBoolean(key))

// the lock for all of it, released on every way out: a protocol that fails to
// start left it locked before, and Close() (CReflector::Start) waited for it for ever
bool CProtocols::Init(void)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	const bool ok = initLocked();
	for (auto &p : m_Protocols)
		if (p->GetProtocolType() == EProtocol::mmdvmclient)
			m_Mmdvm.push_back(static_cast<CMMDVMClientProtocol *>(p.get()));
	// the threads run once every Initialize is done (CProtocol::Go); when one
	// failed, Close() stops them where they wait
	if (ok)
		for (auto &p : m_Protocols)
			p->Go();
	return ok;
}

bool CProtocols::initLocked(void)
{
	{
		if (IS_PROTO_ENABLED(g_Keys.dextra.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<CDextraProtocol>(new CDextraProtocol));
			if (! m_Protocols.back()->Initialize("XRF", EProtocol::dextra, uint16_t(g_Configure.GetUnsigned(g_Keys.dextra.port)), true, true))
				return false;
		}

		if (IS_PROTO_ENABLED(g_Keys.dplus.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<CDplusProtocol>(new CDplusProtocol));
			if (! m_Protocols.back()->Initialize("REF", EProtocol::dplus, uint16_t(g_Configure.GetUnsigned(g_Keys.dplus.port)), true, true))
				return false;
		}

		if (IS_PROTO_ENABLED(g_Keys.dcs.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<CDcsProtocol>(new CDcsProtocol));
			if (! m_Protocols.back()->Initialize("DCS", EProtocol::dcs, uint16_t(g_Configure.GetUnsigned(g_Keys.dcs.port)), true, true))
				return false;
		}

		if (IS_PROTO_ENABLED(g_Keys.mmdvm.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<CDmrmmdvmProtocol>(new CDmrmmdvmProtocol));
			if (! m_Protocols.back()->Initialize(nullptr, EProtocol::dmrmmdvm, uint16_t(g_Configure.GetUnsigned(g_Keys.mmdvm.port)), true, true))
				return false;
		}

		if (g_Configure.Contains(g_Keys.xlxpeer.enable) && g_Configure.GetBoolean(g_Keys.xlxpeer.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<CXlxPeerProtocol>(new CXlxPeerProtocol));
			if (! m_Protocols.back()->Initialize("XLX", EProtocol::xlxpeer, uint16_t(g_Configure.GetUnsigned(g_Keys.xlxpeer.port)), true, true))
				return false;
		}

		if (IS_PROTO_ENABLED(g_Keys.dmrplus.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<CDmrplusProtocol>(new CDmrplusProtocol));
			if (! m_Protocols.back()->Initialize(nullptr, EProtocol::dmrplus, uint16_t(g_Configure.GetUnsigned(g_Keys.dmrplus.port)), true, true))
				return false;
		}

		if (IS_PROTO_ENABLED(g_Keys.ysf.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<CYsfProtocol>(new CYsfProtocol));
			if (! m_Protocols.back()->Initialize("YSF", EProtocol::ysf, uint16_t(g_Configure.GetUnsigned(g_Keys.ysf.port)), true, true))
				return false;
		}

		if (IS_PROTO_ENABLED(g_Keys.m17.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<CM17Protocol>(new CM17Protocol));
			if (! m_Protocols.back()->Initialize("URF", EProtocol::m17, uint16_t(g_Configure.GetUnsigned(g_Keys.m17.port)), true, true))
				return false;
		}

		if (IS_PROTO_ENABLED(g_Keys.p25.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<CP25Protocol>(new CP25Protocol));
			if (! m_Protocols.back()->Initialize("P25", EProtocol::p25, uint16_t(g_Configure.GetUnsigned(g_Keys.p25.port)), true, true))
				return false;
		}

		if (IS_PROTO_ENABLED(g_Keys.nxdn.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<CNXDNProtocol>(new CNXDNProtocol));
			if (! m_Protocols.back()->Initialize("NXDN", EProtocol::nxdn, uint16_t(g_Configure.GetUnsigned(g_Keys.nxdn.port)), true, true))
				return false;
		}

		if (g_Configure.Contains(g_Keys.usrp.enable) && g_Configure.GetBoolean(g_Keys.usrp.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<CUSRPProtocol>(new CUSRPProtocol));
			if (! m_Protocols.back()->Initialize("USRP", EProtocol::usrp, uint16_t(g_Configure.GetUnsigned(g_Keys.usrp.rxport)), true, true))
				return false;
		}

		if (g_Configure.Contains(g_Keys.svx.enable) && g_Configure.GetBoolean(g_Keys.svx.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<CSvxReflectorProtocol>(new CSvxReflectorProtocol));
			if (! m_Protocols.back()->Initialize(nullptr, EProtocol::svxreflector, uint16_t(0), true, true))
				return false;
		}

		if (g_Configure.Contains(g_Keys.svxs.enable) && g_Configure.GetBoolean(g_Keys.svxs.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<CSvxProtocol>(new CSvxProtocol));
			if (! m_Protocols.back()->Initialize("SVX", EProtocol::svx, uint16_t(g_Configure.GetUnsigned(g_Keys.svxs.port)), true, true))
				return false;
		}

		for (size_t i = 0; i < g_Plugins.Size(); i++)
		{
			auto &plugin = g_Plugins.Get(i);
			if (!plugin.IsEnabled())
				continue;
			auto proto = plugin.CreateProtocol();
			if (!proto)
			{
				std::cerr << "Plugin " << plugin.GetName() << " made no protocol" << std::endl;
				return false;
			}
			m_Protocols.emplace_back(std::move(proto));
			if (! m_Protocols.back()->Initialize(plugin.GetType(), g_Plugins.GetId(i), plugin.GetPort(), plugin.HasIPv4(), plugin.HasIPv6()))
				return false;
		}

		if (IS_PROTO_ENABLED(g_Keys.urf.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<CURFProtocol>(new CURFProtocol));
			if (! m_Protocols.back()->Initialize("URF", EProtocol::urf, uint16_t(g_Configure.GetUnsigned(g_Keys.urf.port)), true, true))
				return false;
		}

		if (g_Configure.Contains(g_Keys.g3.enable) && g_Configure.GetBoolean(g_Keys.g3.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<CG3Protocol>(new CG3Protocol));
			if (! m_Protocols.back()->Initialize("XLX", EProtocol::g3, G3_DV_PORT, true, false))	// Icom: IPv4 only
			return false;
		}

		for (unsigned n = 1; n <= MMDVMCLI_MAX_INSTANCES; n++)
		{
			const auto ck = MmdvmClientKeys(n);
			if (!g_Configure.Contains(ck.enable) || !g_Configure.GetBoolean(ck.enable))
				continue;
			uint16_t localport = 0;
			if (g_Configure.Contains(ck.localport))
				localport = uint16_t(g_Configure.GetUnsigned(ck.localport));
			auto cli = std::unique_ptr<CMMDVMClientProtocol>(new CMMDVMClientProtocol(n));
			m_Protocols.emplace_back(std::move(cli));
			if (! m_Protocols.back()->Initialize(nullptr, EProtocol::mmdvmclient, localport, true, true))
				return false;
		}

		if (g_Configure.Contains(g_Keys.openbridge.enable) && g_Configure.GetBoolean(g_Keys.openbridge.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<COpenBridgeProtocol>(new COpenBridgeProtocol));
			if (! m_Protocols.back()->Initialize(nullptr, EProtocol::openbridge, uint16_t(g_Configure.GetUnsigned(g_Keys.openbridge.localport)), true, true))
				return false;
		}

		if (g_Configure.Contains(g_Keys.dcsclient.enable) && g_Configure.GetBoolean(g_Keys.dcsclient.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<CDcsClientProtocol>(new CDcsClientProtocol));
			if (! m_Protocols.back()->Initialize(nullptr, EProtocol::dcsclient, uint16_t(0), true, true))
				return false;
		}

		if (g_Configure.Contains(g_Keys.ysfclient.enable) && g_Configure.GetBoolean(g_Keys.ysfclient.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<CYsfClientProtocol>(new CYsfClientProtocol));
			if (! m_Protocols.back()->Initialize(nullptr, EProtocol::ysfclient, uint16_t(0), true, true))
				return false;
		}

		if (g_Configure.Contains(g_Keys.dextraclient.enable) && g_Configure.GetBoolean(g_Keys.dextraclient.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<CDExtraClientProtocol>(new CDExtraClientProtocol));
			if (! m_Protocols.back()->Initialize(nullptr, EProtocol::dextraclient, uint16_t(0), true, true))
				return false;
		}

		if (g_Configure.Contains(g_Keys.dplusclient.enable) && g_Configure.GetBoolean(g_Keys.dplusclient.enable))
		{
			m_Protocols.emplace_back(std::unique_ptr<CDPlusClientProtocol>(new CDPlusClientProtocol));
			if (! m_Protocols.back()->Initialize(nullptr, EProtocol::dplusclient, uint16_t(0), true, true))
				return false;
		}

		// always there, as the list is fixed from here on: a reload may bring the first service
		m_Protocols.emplace_back(std::unique_ptr<CServiceProtocol>(new CServiceProtocol));
		if (! m_Protocols.back()->Initialize(nullptr, EProtocol::service, uint16_t(0), false, false))
			return false;
	}

	// done
	return true;
}

CProtocol *CProtocols::FindByType(EProtocol type)
{
	for (auto &p : m_Protocols)
	{
		if (p->GetProtocolType() == type)
			return p.get();
	}
	return nullptr;
}

CMMDVMClientProtocol *CProtocols::FindMmdvmClient(unsigned instance)
{
	for (auto *c : MmdvmClients())
		if (c->GetInstance() == instance)
			return c;
	return nullptr;
}

void CProtocols::Close(void)
{
	// take them out under the lock, but stop them without it: a protocol thread
	// may still be waiting for this lock, and stopping waits for that thread
	std::list<std::unique_ptr<CProtocol>> protocols;
	m_Mutex.lock();
	m_Mmdvm.clear();
	protocols.swap(m_Protocols);
	m_Mutex.unlock();

	// stop each protocol's threads while the object is whole; deleting it first left
	// its thread running on a half destroyed object ("pure virtual method called")
	for (auto &protocol : protocols)
		protocol->Close();
	protocols.clear();
}
