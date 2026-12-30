// DmrPrivate -- the DMR side of private calls and private text messages (DmrPrivate.h)
//
// Taken from urfd's MMDVM protocol:
//  Copyright © 2015 Jean-Luc Deltombe (LX3JL). All rights reserved.
//  Copyright © 2021 Thomas A. Early N7TAE
// Licensed under the GNU General Public License v3 or later

#include <string.h>
#include <algorithm>

#include "Global.h"
#include "RejectLog.h"
#include "YSFDefines.h"	// AMBE72_SILENCE
#include "DmrPrivate.h"
#include "BPTC19696.h"
#include "RS129.h"
#include "Golay2087.h"
#include "QR1676.h"

static uint8_t g_DmrSyncBSVoice[]    = { 0x07,0x55,0xFD,0x7D,0xF7,0x5F,0x70 };
static uint8_t g_DmrSyncBSData[]     = { 0x0D,0xFF,0x57,0xD7,0x5D,0xF5,0xD0 };
static uint8_t g_DmrSyncMSData[]     = { 0x0D,0x5D,0x7F,0x77,0xFD,0x75,0x70 };

////////////////////////////////////////////////////////////////////////////////////////
// private calls ([Private], PrivateCalls.h). Every one that goes nowhere leaves one log line

std::shared_ptr<CClient> CDmrPrivateProtocol::ClientAt(const CIp &Ip) const
{
	return g_Reflector.GetLockedClients().FindClient(Ip, m_ProtocolType);
}

bool CDmrPrivateProtocol::IsPrivateOn(void) const
{
	return g_Private.IsEnabled() && CarriesPrivate();
}

bool CDmrPrivateProtocol::AreMessagesOn(void) const
{
	return g_Private.CarriesMessages() && CarriesPrivate();
}

void CDmrPrivateProtocol::Heard(const CDvHeaderPacket &header, CClient &client, uint8_t slot)
{
	if ( const uint32_t id = header.GetMyCallsign().GetDmrid() )
		g_Private.Heard({ id, "" }, client, slot);
}

void CDmrPrivateProtocol::CheckPrivate(void)
{
	if ( !CarriesPrivate() )
	{
		// nothing for those that are over or cut already
		const char *how = "cut: private calls were switched off";
		for ( const auto &s : m_Streams )
			if ( s.second->IsPrivate() )
				g_Private.Cut(s.second->GetModule(), how, s.second->GetStreamId());
		for ( const auto &c : m_PrivateCache )
			g_Private.Cut(c.first, how, c.second.m_dvHeader.GetStreamId());
	}
	CheckLoneBursts();
	CheckMessages();
	HandleData();
	HandleTexts();
	CheckAprs();
	CheckExchanges();
	CheckGroupTexts();
}

void CDmrPrivateProtocol::EndPrivateCalls(const CClient &client, const std::string &why)
{
	const std::string how = "cut: " + why;
	for ( auto &m : m_Messages )
		if ( m.source.get() == &client )
			CutMessage(m, why);
	for ( const auto &s : m_Streams )
		if ( s.second->IsPrivate() && s.second->GetOwnerClient().get() == &client )
			g_Private.Cut(s.second->GetModule(), how, s.second->GetStreamId());
	for ( auto it = m_PrivateCache.begin(); it != m_PrivateCache.end(); )
	{
		const auto route = g_Private.GetRoute(it->first, it->second.m_dvHeader.GetStreamId());
		if ( !route || route->target.get() != &client )
		{
			it++;
			continue;
		}
		g_Private.Cut(it->first, how, it->second.m_dvHeader.GetStreamId());
		SendTerminator(it->second, *route);
		it = m_PrivateCache.erase(it);
	}
	CloseStreamsOf(client.GetIp(), true);
}

void CDmrPrivateProtocol::CutPrivateCall(uint32_t wireId, const char *why)
{
	for ( const auto &c : m_PrivateCache )
		if ( c.second.m_uiWireId == wireId )
			g_Private.Cut(c.first, std::string("cut: ") + why, c.second.m_dvHeader.GetStreamId());
	for ( const auto &m : m_MessagesOut )
		if ( m.streamId == wireId )
			m.state->refused = why;
	for ( auto &e : m_Exchanges )
		if ( e.streamId == wireId )
		{
			EndText(e, DmrClock::now());	// Stop() forgets it
			if ( e.location )
				DropLocation(e);
			else if ( e.x.IsUnderWay() )
			{
				e.texts.front().Drop(why);
				e.texts.pop_front();
			}
			e.x.Stop();
		}
}

bool CDmrPrivateProtocol::OnPrivatePacketIn(const CBuffer &Buffer, const CIp &Ip, bool slots)
{
	if ( !IsDmrd(Buffer) )
		return false;
	const uint8_t flags = Buffer.data()[15];
	const uint8_t slot = !slots ? 0 : (flags & 0x80) ? DMR_SLOT2 : DMR_SLOT1;
	const uint16_t sid = DmrdStreamId(Buffer, slot);
	if ( !(flags & 0x40) )
	{
		// a group call with the 16 bit id of an open private one: it waits for its
		// end, or they would be mixed
		const auto it = m_Streams.find(sid);
		if ( it != m_Streams.end() && it->second->IsPrivate() )
			return true;
		const uint8_t type = flags & 0x0F;
		if ( (flags & 0x30) >> 4 != DMRMMDVM_FRAMETYPE_DATASYNC || type < DMR_DT_CSBK || type > DMR_DT_RATE_1_DATA || DMR_DT_IDLE == type || !TakesGroupTexts() || !AreMessagesOn() )
			return false;
		OnGroupData(Buffer, Ip, slot);
		return true;
	}
	const uint8_t frameType = (flags & 0x30) >> 4;
	const uint8_t dataType = flags & 0x0F;
	const bool voice = (frameType == DMRMMDVM_FRAMETYPE_VOICE) || (frameType == DMRMMDVM_FRAMETYPE_VOICESYNC);
	const uint32_t dst = MAKEDWORD(MAKEWORD(Buffer.data()[10],Buffer.data()[9]),MAKEWORD(Buffer.data()[8],0));
	const bool command = IsCommand(dst);
	// private data is a text message; without private calls it goes nowhere
	if ( !voice && !(frameType == DMRMMDVM_FRAMETYPE_DATASYNC && dataType <= DMR_DT_TERMINATOR_WITH_LC) )
	{
		if ( command || (!IsPrivateOn() && m_Messages.empty()) )
			return false;
		if ( frameType == DMRMMDVM_FRAMETYPE_DATASYNC && dataType <= DMR_DT_RATE_1_DATA && dataType != DMR_DT_IDLE )
			OnPrivateData(Buffer, Ip, slot);
		return true;
	}

	uint32_t id;
	memcpy(&id, Buffer.data() + 16, sizeof(id));
	std::shared_ptr<CPacketStream> stream;
	if ( IsPrivateIn(Ip, slot, id) )
	{
		stream = GetStream(sid, &Ip);
		if ( !stream || !stream->IsPrivate() )
			return true;	// refused, cut or ended
	}
	else
	{
		// after the lookup: the rest of a call goes nowhere, also when a reload switched
		// private calls off meanwhile
		if ( !IsPrivateOn() )
			return false;
		if ( command )
			return false;
		// without its header not at burst A, which has no EMB to tell whether it is
		// encrypted: the next burst opens it
		if ( frameType == DMRMMDVM_FRAMETYPE_VOICESYNC )
		{
			NoteLoneBurst(Buffer, Ip, slot, id);
			return true;
		}
		m_LoneBursts.erase(std::remove_if(m_LoneBursts.begin(), m_LoneBursts.end(), [&](const SLoneBurst &b) { return b.id == id && b.slot == slot && b.ip == Ip; }), m_LoneBursts.end());
		stream = OpenPrivateCall(Buffer, Ip, slot, sid);
		if ( !stream )
			return true;
	}

	if ( voice )
	{
		std::array<std::unique_ptr<CDvFramePacket>, 3> frames;
		CrackVoiceBurst(Buffer, sid, frames);
		for ( auto &f : frames )
			OnDvFramePacketIn(f, &Ip);
	}
	else if ( dataType == DMR_DT_VOICE_PI_HEADER )
	{
		g_Private.Cut(stream->GetModule(), "cut: encrypted", stream->GetStreamId());
	}
	else if ( std::unique_ptr<CDvFramePacket> last; IsValidDvLastFramePacket(Buffer, last, DMR_PRIVATE_CALL, sid) )
		OnDvFramePacketIn(last, &Ip);
	return true;
}

// the two stations of a private packet
SPrivateLog CDmrPrivateProtocol::PrivateLog(const char *what, const CBuffer &Buffer) const
{
	const uint8_t *p = Buffer.data();
	return { what, LogName(), { ResolveBaseId(MAKEDWORD(MAKEWORD(p[7],p[6]),MAKEWORD(p[5],0))), "" }, { MAKEDWORD(MAKEWORD(p[10],p[9]),MAKEWORD(p[8],0)), "" } };
}

// the hotspot is not logged in: once an hour, anyone can send this
void CDmrPrivateProtocol::DropNotLoggedIn(const SPrivateLog &log, const CIp &Ip) const
{
	if ( RejectLog((log.source + ": private calls and messages without a login").c_str(), Ip.GetAddress()) )
		log.Drop("its hotspot is not logged in");
}

// the called station's protocol when it takes the bursts of a message as they are, nullptr: only a text
static CDmrPrivateProtocol *DmrSide(const SPrivateRoute &route)
{
	return dynamic_cast<CDmrPrivateProtocol *>(route.protocol);
}

void CDmrPrivateProtocol::OnPrivateData(const CBuffer &Buffer, const CIp &Ip, uint8_t slot)
{
	SPrivateData out;
	g_Reflector.GetClients();
	const auto client = ClientAt(Ip);
	const bool goes = client && RelayMessage(Buffer, client, slot, out);
	g_Reflector.ReleaseClients();
	if ( !client )
		DropNotLoggedIn(PrivateLog("Private message", Buffer), Ip);
	else if ( goes )
		GiveData(out);
}

// a burst goes to the called station's protocol, without the clients lock
void CDmrPrivateProtocol::GiveData(const SPrivateData &out)
{
	auto *protocol = DmrSide(*out.route);
	if ( protocol == this )
		SendData(out);
	else if ( !protocol->PushData(out) )
		out.state->refused = "too many messages wait";
}

bool CDmrPrivateProtocol::IsMessageRefused(const CBuffer &Buffer, const CClient &client, uint8_t slot) const
{
	const auto log = PrivateLog("Private message", Buffer);
	return std::any_of(m_Messages.begin(), m_Messages.end(), [&](const SMessage &m) { return m.source.get() == &client && m.slot == slot && m.src == log.from.dmrid && m.dst == log.to.dmrid && m.over && !m.handed && !m.ended; });
}

// a burst of a message, with the clients locked: true when it goes on, as out has it. A message
// begins with its first preamble or header
bool CDmrPrivateProtocol::RelayMessage(const CBuffer &Buffer, const std::shared_ptr<CClient> &client, uint8_t slot, SPrivateData &out)
{
	const uint8_t dataType = Buffer.data()[15] & 0x0F;
	const auto log = PrivateLog("Private message", Buffer);
	if ( !log.from.dmrid && !log.to.dmrid )
		return false;		// what a hotspot makes of a damaged header alone
	std::string why;	// the burst is not carried
	SHeldBurst b { {}, dataType, {} };
	auto &burst = b.info;
	memcpy(b.burst.data(), Buffer.data() + 20, b.burst.size());
	const bool carried = RelayedData(b.burst.data(), dataType, why, &burst);

	auto it = std::find_if(m_Messages.begin(), m_Messages.end(), [&](const SMessage &m) { return m.source == client && m.slot == slot && m.src == log.from.dmrid && m.dst == log.to.dmrid && !m.ended; });
	// the next packet of the two
	const bool next = it != m_Messages.end() && it->seen && (EDataBurst::preamble == burst.kind || EDataBurst::header == burst.kind);
	const auto *exchange = FindExchange(client, slot, log.from.dmrid, log.to.dmrid);
	if ( next && 2 == it->seen && it->hold && it->open && !it->over && !it->data.Get().confirmed && !it->data.Get().wantsAck )
	{
		// the last block of a held packet did not come, and its radio does not wait to be asked for it
		if ( it->route && !IsListening(exchange) )
			PassHeld(*it, it->held);
		else
			it->log.Drop("blocks are missing");
	}
	if ( next && !it->over && !it->read && (it->wasHeld || IsListening(exchange)) )
	{
		// this one may have to be read
		it->ended = true;
		it = m_Messages.end();
	}
	if ( it == m_Messages.end() )
	{
		if ( !IsPrivateOn() )
			return false;
		m_Messages.push_back({ client, slot, log.from.dmrid, log.to.dmrid, log });
		it = std::prev(m_Messages.end());
	}
	auto &m = *it;
	m.time.start();
	if ( m.over && next && IsPrivateOn() )
	{
		m = { client, slot, m.src, m.dst, log };
		m.time.start();
	}
	if ( DMR_DT_DATA_HEADER == dataType )
		m.seen = 1;
	else if ( EDataBurst::block == burst.kind )
		m.seen = 2;
	else if ( EDataBurst::preamble == burst.kind )
		m.seen = 0;
	if ( m.over )
	{
		if ( carried )
			Learn(m, b);
		return false;
	}
	// for the line of one that is dropped here; a text that is read gets its length instead
	if ( EDataBurst::header == burst.kind )
		m.log.size = (burst.response && !m.read) ? "response" : "";

	if ( carried )
	{
		if ( burst.dst && burst.dst != m.dst )
			why = "addressed to another station";
		else if ( !burst.dst && !m.header )
			why = "its header did not come";
		// the second header is missing: MMDVMHost, for one, never sends it on
		else if ( EDataBurst::block == burst.kind && m.secondFollows )
			why = "encrypted";
	}
	if ( !why.empty() )
	{
		// a control block among the preambles does not end it, a refused header does. A damaged
		// one of a message that is read does not: the radio sends the packet again
		if ( m.read && DMR_DT_DATA_HEADER == dataType && EDataBurst::other == burst.kind )
		{
			m.data = CDmrDataAssembler();
			m.held.clear();
			m.kind.clear();
			m.open = m.header = false;
			m.why = why;
			m.again = true;
			m.failed = SMessage::EFailed::damaged;
			m.quiet = false;
		}
		else if ( DMR_DT_DATA_HEADER == dataType || "encrypted" == why )
		{
			m.over = true;
			m.log.Drop(why);
		}
		else if ( m.why.empty() )
			m.why = why;
		return false;
	}

	if ( !m.route && !m.read )
	{
		if ( !client->IsLink() && AreMessagesOn() && g_Reflector.GetAprs().IsNumber(m.dst) )
			m.aprs = m.read = m.hold = OpenAprs(m, Buffer);
		else if ( IsListening(exchange) )
		{
			// most likely the answer to what goes out there: read, also when that station has left
			m.read = true;
			m.hold = exchange->dmr;
			m.pair = exchange->pair;
			m.log.target = exchange->side;
		}
		else if ( (m.route = OpenMessage(m, Buffer)) )
		{
			m.hold = m.route->translate;
			m.read = m.hold || !DmrSide(*m.route);
			m.pair = m.route->pair;
		}
	}
	else if ( m.route && (!m.read || m.hold) )
	{
		if ( const char *end = WhyNotOn(m) )
		{
			m.log.Drop(end);
			m.route = nullptr;
			m.read = m.hold = false;
		}
	}
	if ( !m.route && !m.read )
	{
		m.over = true;
		m.passed.clear();
		Learn(m, b);
		return false;
	}
	// the hotspot itself sends: nothing goes out to it, and the answer waits
	TakePrivateSlot(*client, slot, kPrivateData, m.pair, true);
	if ( m.read )
	{
		if ( m.hold )
		{
			// a new packet, the one before had no end
			if ( (EDataBurst::preamble == burst.kind || EDataBurst::header == burst.kind) && !m.held.empty() && EDataBurst::preamble != m.held.back().info.kind )
				m.held.clear();
			m.held.push_back(b);
			// a response that is not for urfd
			if ( m.aprs && EDataBurst::header == burst.kind && burst.response && !IsListening(exchange) )
			{
				PassAprs(m, Buffer, m.held);
				return false;
			}
			// no text, or none that can be read
			if ( m.route && EDataBurst::header == burst.kind && (burst.response || burst.secondFollows) && !IsListening(exchange) )
			{
				PassHeld(m, m.held);
				return false;
			}
		}
		ReadBurst(m, burst, Buffer);
		return false;
	}
	if ( !PassBurst(m, b, out) )
		return false;
	if ( m.passed.empty() && !IsBehind(m) )
		return true;
	m.passed.push_back(out);	// behind those that were held
	return false;
}

// why a message that is under way does not go on, nullptr: it does. With the clients locked
const char *CDmrPrivateProtocol::WhyNotOn(const SMessage &m) const
{
	const auto &r = *m.route;
	if ( !AreMessagesOn() )
		return "messages were switched off";
	if ( !g_Reflector.GetLockedClients().IsClient(r.target) )
		return "the called station's client is gone";
	if ( m.hold && r.protocol->WaitsForSlot(*r.target, r.targetSlot, r.pair) )
		return nullptr;
	return r.protocol->TakePrivateSlot(*r.target, r.targetSlot, kPrivateData, r.pair, false) ? nullptr : "the called station talks itself";
}

// a burst that goes on as it came: true when it goes out, as out has it
bool CDmrPrivateProtocol::PassBurst(SMessage &m, const SHeldBurst &b, SPrivateData &out)
{
	// to a hotspot one preamble of several in a row: MMDVMHost makes 15 of each, and its queue
	// would run over with the 15 or 16 a radio sends
	const auto &burst = b.info;
	const bool again = (EDataBurst::preamble == burst.kind && m.preamble);
	m.preamble = (EDataBurst::preamble == burst.kind);
	if ( again && !DmrSide(*m.route)->TakesAllPreambles() )
		return false;

	if ( EDataBurst::header == burst.kind )
	{
		m.secondFollows = burst.secondFollows;
		m.response = burst.response && (m.response || !m.header);
		m.header = true;
	}
	else if ( EDataBurst::second == burst.kind )
		m.secondFollows = false;
	else if ( EDataBurst::block == burst.kind )
		m.blocks++;
	Learn(m, b);

	out.route = m.route;
	out.dataType = b.dataType;
	out.burst = b.burst;
	out.state = m.state;
	return true;
}

// a message that was held is not to be translated: it goes on as it came
void CDmrPrivateProtocol::PassHeld(SMessage &m, std::vector<SHeldBurst> held)
{
	m.read = m.hold = m.over = m.open = m.again = m.quiet = false;
	m.header = m.secondFollows = false;
	m.failed = SMessage::EFailed::none;
	m.why.clear();
	m.log.size.clear();
	m.wasHeld = true;
	m.nextPassed = DmrClock::now();
	SPrivateData out;
	for ( const auto &b : held )
	{
		if ( EDataBurst::header == b.info.kind && b.info.response )
			m.log.size = "response";
		if ( PassBurst(m, b, out) )
			m.passed.push_back(out);
	}
	m.held.clear();
}

// what the same two sent before still goes out
bool CDmrPrivateProtocol::IsBehind(const SMessage &m) const
{
	for ( const auto &before : m_Messages )
	{
		if ( &before == &m )
			break;
		if ( before.src == m.src && before.dst == m.dst && !before.passed.empty() )
			return true;
	}
	return false;
}

// the next burst of those when it is due, without the clients lock
void CDmrPrivateProtocol::SendPassed(SMessage &m)
{
	const auto now = DmrClock::now();
	if ( now < m.nextPassed )
		return;
	g_Reflector.GetClients();
	const char *end = WhyNotOn(m);
	g_Reflector.ReleaseClients();
	if ( end )
	{
		if ( !m.over )
			m.log.Drop(end);
		m.over = true;
		m.passed.clear();
		return;
	}
	GiveData(m.passed.front());
	m.passed.pop_front();
	// also for the next message of the two
	for ( auto &o : m_Messages )
		if ( o.src == m.src && o.dst == m.dst )
			o.nextPassed = now + kDmrBurstTime;
	m.time.start();
}

// what the packet that has ended says of its radio's format
void CDmrPrivateProtocol::NoteFormat(const SMessage &m)
{
	if ( EDmrDataError::none != m.data.Error() || m.data.Get().IsResponse() )
		return;
	SDmrText text;
	const auto format = DecodeDmrText(m.data.Get(), text);
	if ( EDmrTextFormat::unknown != format && !text.isAck && !text.utf8.empty() )
		g_Private.Wrote(m.src, { format, text.radioPort, text.port });
	else if ( kDmrRegistrationPort == text.port )
		g_Private.Registered(m.src);
}

// a burst of a message that is not read, also of one that goes nowhere: only for its kind and
// the radio's format. Responses are left out, they have no line when they are delivered
void CDmrPrivateProtocol::Learn(SMessage &m, const SHeldBurst &b)
{
	if ( !m.heard || EDataBurst::preamble == b.info.kind || b.info.response )
		return;
	if ( m.data.Add(b.dataType, b.burst.data()) && EDmrDataError::none == m.data.Error() )
	{
		m.kind = DmrKind(m.data);
		NoteFormat(m);
	}
}

// with an exchange between radios also shortly after its last acknowledgement: the response to
// that is not the other radio's
bool CDmrPrivateProtocol::IsListening(const SExchange *e)
{
	return e && (e->dmr ? e->x.IsListening(DmrClock::now()) : e->x.IsBusy());
}

// whether its station may send at all
bool CDmrPrivateProtocol::AdmitMessage(SMessage &m, const CBuffer &Buffer)
{
	const auto header = CrackHeader(Buffer, 0, ' ');
	const char *why = nullptr;
	if ( !g_GateKeeper.MayTransmit(header->GetMyCallsign(), m.source->GetIp(), m_ProtocolType, ' ', false) )
		why = "the station may not transmit";
	else if ( !m.src || !m.dst )
		why = "no DMR ID";
	if ( why )
	{
		m.log.Drop(why);
		return false;
	}
	Heard(*header, *m.source, m.slot);
	m.heard = true;
	m.state = std::make_shared<SMessageState>();
	return true;
}

// read: its text was read already
std::shared_ptr<const SPrivateRoute> CDmrPrivateProtocol::OpenMessage(SMessage &m, const CBuffer &Buffer, bool read)
{
	if ( !AdmitMessage(m, Buffer) )
		return nullptr;
	return g_Private.FindMessageTarget(m.log, { m.src, "" }, { m.dst, "" }, m.source, m.slot, true, read);
}

// a message under way ends here, one whose last burst is longer ago has come to its end
void CDmrPrivateProtocol::CutMessage(SMessage &m, const std::string &why)
{
	if ( m.over || m.time.time() > MMDVM_DATA_GAP )
		return;
	m.over = true;
	m.passed.clear();
	if ( m.read ? !m.quiet : !m.response )
		m.log.Drop(why);
}

// the messages that have ended: one line each, but none for a response that was delivered
void CDmrPrivateProtocol::CheckMessages(void)
{
	for ( auto it = m_Messages.begin(); it != m_Messages.end(); )
	{
		if ( !AreMessagesOn() )
			CutMessage(*it, "messages were switched off");
		if ( const char *why = (it->state && !it->over) ? it->state->refused.load() : nullptr )
		{
			it->over = true;
			it->passed.clear();
			it->log.Drop(why);
		}
		if ( it->hold && !it->over && !it->quiet )
		{
			const bool there = g_Reflector.GetClients()->IsClient(it->source);
			g_Reflector.ReleaseClients();
			if ( !there )
			{
				it->over = true;
				it->log.Drop("the caller's client is gone");
			}
		}
		if ( !it->passed.empty() )
		{
			if ( !IsBehind(*it) )
				SendPassed(*it);
			it++;
			continue;
		}
		// a pause ends a packet that is read, its last block was lost
		if ( it->open && !it->over && it->time.time() > DMR_PACKET_PAUSE )
			ReadPacket(*it, nullptr);
		if ( it->time.time() <= (it->again && !it->over ? DMR_REPEAT_WAIT : STREAM_TIMEOUT) )
		{
			it++;
			continue;
		}
		if ( it->read )
		{
			if ( !it->kind.empty() )
				it->log.size = it->kind;
			if ( !it->over && !it->quiet )
				it->log.Drop(it->why.empty() ? "only its preambles came" : it->why);
		}
		else if ( !it->over && !it->header )
			it->log.Drop(it->why.empty() ? "only its preambles came" : it->why);
		else if ( !it->over && !it->response )
		{
			it->log.size = (it->kind.empty() ? DmrKind(it->data) : it->kind) + ", " + std::to_string(it->blocks) + (1 == it->blocks ? " block" : " blocks");
			m_MessageEnds.push_back({ it->log, it->state });
		}
		it = m_Messages.erase(it);
	}
	// the line of one that waits at the called side comes when it went out there or was cut
	for ( auto it = m_MessageEnds.begin(); it != m_MessageEnds.end(); )
	{
		const auto end = it->state->End();
		if ( EMessageEnd::none == end )
		{
			it++;
			continue;
		}
		if ( EMessageEnd::dropped == end )
			it->log.Drop(it->state->refused.load());
		else
			it->log.Write("delivered");
		it = m_MessageEnds.erase(it);
	}
}

bool CDmrPrivateProtocol::PushData(const SPrivateData &data)
{
	{
		std::lock_guard<std::mutex> lock(m_DataMutex);
		if ( m_Data.size() >= kMaxData )
			return false;
		m_Data.push_back(data);
	}
	Wake();
	return true;
}

void CDmrPrivateProtocol::HandleData(void)
{
	std::deque<SPrivateData> bursts;
	{
		std::lock_guard<std::mutex> lock(m_DataMutex);
		bursts.swap(m_Data);
	}
	for ( const auto &data : bursts )
		SendData(data);
	for ( auto &m : m_MessagesOut )
		m.state->waits = IsMessageWaiting(m.streamId);
	// later than the caller's side forgets the message
	m_MessagesOut.erase(std::remove_if(m_MessagesOut.begin(), m_MessagesOut.end(), [](const SMessageOut &m) { return !m.state->waits && m.time.time() > 2 * STREAM_TIMEOUT; }), m_MessagesOut.end());
}

// a burst goes out, with the stream ID and the sequence number of its message there
void CDmrPrivateProtocol::SendData(const SPrivateData &data)
{
	if ( data.state->refused )
		return;
	const auto &r = *data.route;
	auto it = std::find_if(m_MessagesOut.begin(), m_MessagesOut.end(), [&](const SMessageOut &m) { return m.route == data.route; });
	if ( it == m_MessagesOut.end() )
	{
		m_MessagesOut.push_back({ data.route, data.state, PrivateStreamId(r.source.get(), uint32_t(m_Rng()) | 1) });	// never 0
		it = std::prev(m_MessagesOut.end());
	}
	it->time.start();
	auto packet = DataPacket(r.from.dmrid, r.to.dmrid, r.targetSlot, it->streamId, it->seq++, data.dataType, data.burst.data());
	SendPrivate(packet, *r.target);
}

CBuffer CDmrPrivateProtocol::DataPacket(uint32_t src, uint32_t dst, uint8_t slot, uint32_t streamId, uint8_t seq, uint8_t dataType, const uint8_t *burst, bool unit)
{
	CBuffer packet;
	packet.Append((const uint8_t *)"DMRD", 4);
	packet.Append(seq);
	AppendDmrIdToBuffer(&packet, src);
	AppendDmrIdToBuffer(&packet, dst);
	AppendDmrRptrIdToBuffer(&packet, 0);
	packet.Append(uint8_t((DMRMMDVM_FRAMETYPE_DATASYNC << 4) | dataType));
	packet.Append(streamId);
	packet.Append(burst, 33);
	packet.Append(uint8_t(0));	// BER
	packet.Append(uint8_t(0));	// RSSI
	AddressTo(packet, slot, dst, 0, unit);
	return packet;
}

// a burst A that opens no call: when nothing follows it, CheckLoneBursts logs it
void CDmrPrivateProtocol::NoteLoneBurst(const CBuffer &Buffer, const CIp &Ip, uint8_t slot, uint32_t id)
{
	for ( auto &b : m_LoneBursts )
		if ( b.id == id && b.slot == slot && b.ip == Ip )
		{
			b.time.start();
			return;
		}
	g_Reflector.GetClients();
	const auto client = ClientAt(Ip);
	g_Reflector.ReleaseClients();
	const auto log = PrivateLog("Private call", Buffer);
	if ( client )
		m_LoneBursts.push_back({ Ip, slot, id, CTimer(), log });
	else
		DropNotLoggedIn(log, Ip);
}

void CDmrPrivateProtocol::CheckLoneBursts(void)
{
	for ( auto it = m_LoneBursts.begin(); it != m_LoneBursts.end(); )
	{
		if ( it->time.time() > STREAM_TIMEOUT )
		{
			it->log.Drop("only one voice burst came");
			it = m_LoneBursts.erase(it);
		}
		else
			it++;
	}
}

// the first packet of a private transmission: a header, or voice when that was lost
std::shared_ptr<CPacketStream> CDmrPrivateProtocol::OpenPrivateCall(const CBuffer &Buffer, const CIp &Ip, uint8_t slot, uint16_t sid)
{
	const auto log = PrivateLog("Private call", Buffer);
	g_Reflector.GetClients();
	auto client = ClientAt(Ip);
	g_Reflector.ReleaseClients();
	if ( !client )
	{
		DropNotLoggedIn(log, Ip);
		return nullptr;
	}

	uint32_t id;	// the whole one, not the 16 bits of DmrdStreamId
	memcpy(&id, Buffer.data() + 16, sizeof(id));
	m_PrivateIn.push_back({ Ip, slot, id, CTimer() });

	if ( ((Buffer.data()[15] & 0x30) >> 4) == DMRMMDVM_FRAMETYPE_DATASYNC )
	{
		if ( (Buffer.data()[15] & 0x0F) == DMR_DT_TERMINATOR_WITH_LC )
			return log.Drop("only its end came");
		// the privacy header, or the privacy bit of a voice LC header's service options
		uint8_t lc[12];
		CBPTC19696().decode(Buffer.data() + 20, lc);
		if ( (Buffer.data()[15] & 0x0F) == DMR_DT_VOICE_PI_HEADER || (lc[2] & 0x40) )
			return log.Drop("encrypted");
	}
	else
	{
		// the PI bit of a voice burst's EMB (colour code, PI, LCSS and a parity bit)
		const uint8_t *burst = Buffer.data() + 20;
		const uint8_t emb[2] = { uint8_t((burst[13] << 4) | (burst[14] >> 4)), uint8_t((burst[18] << 4) | (burst[19] >> 4)) };
		if ( CQR1676::decode(emb) & 0x08 )
			return log.Drop("encrypted");
	}
	auto header = CrackHeader(Buffer, sid, ' ');
	if ( !g_GateKeeper.MayTransmit(header->GetMyCallsign(), Ip, m_ProtocolType, ' ', false) )
		return log.Drop("the station may not transmit");

	if ( !log.from.dmrid || !log.to.dmrid )
		return log.Drop("no DMR ID");
	g_Reflector.GetClients();
	Heard(*header, *client, slot);
	auto stream = g_Private.Open(header, log.from, log.to, client, slot);
	if ( stream )
		m_Streams[sid] = stream;
	g_Reflector.ReleaseClients();
	return stream;
}

bool CDmrPrivateProtocol::TakePrivateSlot(CClient &client, uint8_t slot, char code, uint64_t pair, bool own)
{
	auto *owner = SlotOwner(client, slot);
	if ( !owner )	// no slots: never busy; else one it does not have
		return 0 == slot && !SlotOwner(client, DMR_SLOT1);
	// a message does not go into a call that runs, not even between the same two stations. The
	// channel may be in another call already
	if ( !own && kPrivateData == code && g_Private.IsOpen(owner->mod, owner->pair) && owner->time.time() < MMDVM_SLOT_HANGTIME )
		return false;
	return owner->TakePrivate(code, pair, own);
}

bool CDmrPrivateProtocol::IsPrivateSlotFree(CClient &client, uint8_t slot, uint64_t pair) const
{
	const auto *owner = SlotOwner(client, slot);
	return owner ? SSlotOwner(*owner).TakePrivate(PrivateCode(0), pair, false) : 0 == slot && !SlotOwner(client, DMR_SLOT1);
}

bool CDmrPrivateProtocol::WaitsForSlot(const CClient &client, uint8_t slot, uint64_t pair) const
{
	const auto *owner = SlotOwner(const_cast<CClient &>(client), slot);
	return owner && owner->HasMessage(pair);
}

void CDmrPrivateProtocol::HandlePrivatePacket(const CPacket &packet)
{
	const char code = packet.GetPacketModule();
	const auto route = g_Private.GetRoute(code, packet.GetStreamId());
	if ( !route )
	{
		m_PrivateCache.erase(code);	// the target is gone
		return;
	}
	const uint32_t src = route->from.dmrid, dst = route->to.dmrid;

	std::vector<CBuffer> out;
	uint32_t streamId = 0;
	const bool last = packet.IsDvFrame() && packet.IsLastPacket();
	if ( packet.IsDvHeader() )
	{
		auto &cache = m_PrivateCache[code] = CDmrmmdvmStreamCacheItem();
		StartCache(cache, static_cast<const CDvHeaderPacket &>(packet));
		cache.m_bPrivate = true;
		cache.m_VoiceLC = VoiceLC(src, dst, true);
		cache.m_uiWireId = streamId = PrivateStreamId(route->source.get(), packet.GetStreamId());
		out.emplace_back();
		EncodeMMDVMHeaderPacket(cache.m_dvHeader, cache.m_uiSeqId++, &out.back(), dst, 0, true);
	}
	else
	{
		const auto it = m_PrivateCache.find(code);
		if ( it == m_PrivateCache.end() || it->second.m_dvHeader.GetStreamId() != packet.GetStreamId() )
			return;
		auto &cache = it->second;
		streamId = cache.m_uiWireId;
		CBuffer burst;
		if ( EncodeBurst(cache, packet, &burst, 0) )
			out.push_back(burst);
		if ( last )
		{
			out.emplace_back();
			EncodeLastMMDVMPacket(cache.m_dvHeader, cache.m_uiSeqId, &out.back(), dst, 0, true);
		}
	}
	if ( out.empty() )
		return;

	g_Reflector.GetClients();
	auto *owner = SlotOwner(*route->target, route->targetSlot);
	// its own key-up has taken the slot: the rest of this call does not go out
	const bool holds = !owner || owner->mod == code;
	if ( owner && holds )
		owner->Set(code);
	g_Reflector.ReleaseClients();
	if ( holds )
	{
		for ( auto &p : out )
		{
			AddressTo(p, route->targetSlot, dst, 0, true);
			memcpy(p.data() + 16, &streamId, sizeof(streamId));
			SendPrivate(p, *route->target);
		}
	}
	else
		g_Private.TargetTalks(code, packet.GetStreamId());
	// a network waits for the end of a call, unlike a hotspot that talks itself
	const bool ends = !holds && route->target->IsLink();
	if ( ends && !packet.IsDvHeader() )
	{
		auto &cache = m_PrivateCache[code];
		cache.m_uiSeqId -= out.size() - (last ? 1 : 0);	// the burst that does not go out
		SendTerminator(cache, *route);
	}
	if ( last || ends )
		m_PrivateCache.erase(code);
}

// the end of a call going out
void CDmrPrivateProtocol::SendTerminator(CDmrmmdvmStreamCacheItem &cache, const SPrivateRoute &route)
{
	CBuffer out;
	EncodeLastMMDVMPacket(cache.m_dvHeader, cache.m_uiSeqId, &out, route.to.dmrid, 0, true);
	AddressTo(out, route.targetSlot, route.to.dmrid, 0, true);
	memcpy(out.data() + 16, &cache.m_uiWireId, sizeof(cache.m_uiWireId));
	SendPrivate(out, *route.target);
}

////////////////////////////////////////////////////////////////////////////////////////
// texts between a radio and a station of another protocol, or a radio of another format
// (DmrExchange.h). Never in the log

// a burst of a message that is read, with the clients locked
void CDmrPrivateProtocol::ReadBurst(SMessage &m, const SDataBurst &burst, const CBuffer &Buffer)
{
	if ( EDataBurst::preamble == burst.kind )
		return;
	if ( EDataBurst::header == burst.kind )
	{
		m.secondFollows = burst.secondFollows;
		m.header = m.open = true;
	}
	else if ( EDataBurst::second == burst.kind )
		m.secondFollows = false;
	if ( m.data.Add(Buffer.data()[15] & 0x0F, Buffer.data() + 20) )
		ReadPacket(m, &Buffer);
}

// a held packet that is not to be translated: what is no text, none that can be read, or one in the
// called radio's format. A damaged one neither, unless its radio sends it again when it is asked to
static bool GoesAsItIs(const CDmrDataAssembler &data, EDmrTextFormat called)
{
	const auto &packet = data.Get();
	if ( EDmrDataError::crc == data.Error() || EDmrDataError::incomplete == data.Error() )
		return !packet.confirmed && !packet.wantsAck;
	SDmrText text;
	const auto format = (EDmrDataError::none == data.Error()) ? DecodeDmrText(packet, text) : EDmrTextFormat::unknown;
	return EDmrTextFormat::unknown == format || text.isAck || text.utf8.empty() || format == called;
}

// a packet has ended: with this burst, the clients locked, or without one in a pause (it is damaged then)
void CDmrPrivateProtocol::ReadPacket(SMessage &m, const CBuffer *Buffer)
{
	m.open = false;
	m.kind.clear();
	const auto now = DmrClock::now();
	const auto &packet = m.data.Get();
	NoteFormat(m);
	std::vector<SHeldBurst> held;
	held.swap(m.held);
	if ( m.hold && m.route && !IsListening(FindExchange(m.source, m.slot, m.src, m.dst)) && GoesAsItIs(m.data, g_Private.TextFormatFor(m.route->to.dmrid)) )
		return PassHeld(m, held);
	if ( m.aprs && Buffer && !IsListening(FindExchange(m.source, m.slot, m.src, m.dst)) && EDmrDataError::none == m.data.Error() )
	{
		// the acknowledgement of a text the network sent from the number
		SDmrText ack;
		DecodeDmrText(packet, ack);
		if ( ack.isAck )
		{
			PassAprs(m, *Buffer, std::move(held));
			return;
		}
	}
	auto &exchange = GetExchange(m.source, m.slot, m.src, m.dst, m.pair);
	const auto got = exchange.x.Received(m.data, now);
	const auto &text = exchange.x.Text();
	if ( m.aprs && Buffer && (EDmrGot::text == got || EDmrGot::repeat == got || EDmrGot::unknown == got) )
		return ReadAprs(m, *Buffer, exchange, got, std::move(held));
	switch ( got )
	{
	case EDmrGot::nothing:
		// the damaged packet before a whole TMS acknowledgement was the same. Another one that
		// the radio gave up still has its line, a refused control block alone has none
		if ( text.isAck && SMessage::EFailed::damaged == m.failed )
		{
			m.failed = SMessage::EFailed::none;
			m.why.clear();
			m.again = false;
		}
		m.quiet = (SMessage::EFailed::none == m.failed);
		return;
	case EDmrGot::repeat:
	{
		auto log = m.log;
		log.SetCharacters(text.utf8);
		log.Write("the same text again, not delivered twice");
		m.failed = SMessage::EFailed::none;
		m.quiet = true;
		m.again = false;
		return;
	}
	case EDmrGot::damaged:
	case EDmrGot::unknown:
		if ( m.hold && EDmrGot::unknown == got && Buffer )
		{
			if ( m.route || (m.route = OpenMessage(m, *Buffer)) )
				PassHeld(m, held);
			else
				m.over = true;
			return;
		}
		m.quiet = false;
		m.failed = (EDmrGot::damaged == got) ? SMessage::EFailed::damaged : SMessage::EFailed::unknown;
		m.again = packet.confirmed || packet.wantsAck;
		if ( EDmrGot::damaged == got )
			m.why = (EDmrDataError::crc == m.data.Error()) ? "damaged" : "blocks are missing";
		else if ( EDmrDataError::none == m.data.Error() && EDmrTextFormat::unknown != exchange.x.TextFormat() )
			m.why = "no text in it";
		else
		{
			m.kind = DmrKind(m.data);
			m.why = "unknown format (SAP " + std::to_string(packet.sap) + ", DPF " + std::to_string(packet.dpf) + ", port " + std::to_string(text.port) + ")";
		}
		return;
	case EDmrGot::text:
		break;
	}

	// written or dropped here, or by the other protocol
	m.over = true;
	if ( !m.route && !(m.route = OpenMessage(m, *Buffer, true)) )
		return;
	exchange.side = m.log.target;
	exchange.dmr = DmrSide(*m.route);
	m.log.SetCharacters(text.utf8);
	if ( exchange.dmr )
	{
		const auto format = g_Private.TextFormatFor(m.route->to.dmrid);
		if ( m.hold && (m.route->target->IsLink() || format == exchange.x.TextFormat()) )
			return PassHeld(m, held);
		m.log.size = std::string("text, ") + DmrFormatName(exchange.x.TextFormat()) + " to " + DmrFormatName(format);
	}
	const SPrivateText handed { m.route, m.log, text.utf8 };
	if ( !exchange.handed && m.route->protocol->PushText(handed) )
	{
		exchange.handed = handed.state;
		m.handed = true;
	}
	else
		m.log.Drop("too many messages wait");
}

CDmrPrivateProtocol::SExchange *CDmrPrivateProtocol::FindExchange(const std::shared_ptr<CClient> &client, uint8_t slot, uint32_t radio, uint32_t station)
{
	const auto it = std::find_if(m_Exchanges.begin(), m_Exchanges.end(), [&](const SExchange &e) { return e.client == client && e.slot == slot && e.radio == radio && e.station == station; });
	return it == m_Exchanges.end() ? nullptr : &*it;
}

CDmrPrivateProtocol::SExchange &CDmrPrivateProtocol::GetExchange(const std::shared_ptr<CClient> &client, uint8_t slot, uint32_t radio, uint32_t station, uint64_t pair)
{
	auto *e = FindExchange(client, slot, radio, station);
	if ( !e )
	{
		m_Exchanges.push_back({ client, slot, radio, station, pair, CDmrExchange(radio, station, uint16_t(m_Rng())) });
		e = &m_Exchanges.back();
	}
	e->pair = pair;
	return *e;
}

// a text for a radio (CProtocol::HandleTexts)
void CDmrPrivateProtocol::DeliverText(const SPrivateText &text)
{
	const auto &r = *text.route;
	auto &e = GetExchange(r.target, r.targetSlot, r.to.dmrid, r.from.dmrid, r.pair);
	e.side = text.log.source;
	if ( e.texts.size() >= kMaxTexts )
		text.Drop("too many messages wait");
	else
	{
		e.dmr = r.translate;
		e.texts.push_back(text);
		// a radio that wrote it gets its acknowledgement now, not when this one has confirmed it
		*text.state = SPrivateText::delivered;
	}
}

void CDmrPrivateProtocol::CheckExchanges(void)
{
	// the clients are locked only when there is something to do
	if ( std::any_of(m_Exchanges.begin(), m_Exchanges.end(), [](const SExchange &e) { return e.IsActive(); }) )
	{
		std::vector<std::pair<CBuffer, std::shared_ptr<CClient>>> out;
		g_Reflector.GetClients();
		for ( auto &e : m_Exchanges )
			RunExchange(e, out);
		g_Reflector.ReleaseClients();
		for ( auto &o : out )
			SendPrivate(o.first, *o.second);
	}
	const auto now = DmrClock::now();
	m_Exchanges.erase(std::remove_if(m_Exchanges.begin(), m_Exchanges.end(), [&](const SExchange &e) { return !e.IsActive() && e.x.IsOver(now); }), m_Exchanges.end());
}

////////////////////////////////////////////////////////////////////////////////////////
// texts to a talkgroup: read whole and written anew for every other client on the module.
// Other data (positions, for one) goes nowhere

void CDmrPrivateProtocol::OnGroupData(const CBuffer &Buffer, const CIp &Ip, uint8_t slot)
{
	const uint8_t dataType = Buffer.data()[15] & 0x0F;
	const uint8_t *burst = Buffer.data() + 20;
	auto log = PrivateLog("Group message", Buffer);
	std::string why;
	SDataBurst info;
	RelayedData(burst, dataType, why, &info);

	g_Reflector.GetClients();
	const auto client = ClientAt(Ip);
	auto it = std::find_if(m_GroupsIn.begin(), m_GroupsIn.end(), [&](const SGroupIn &g) { return g.client == client && g.slot == slot && g.src == log.from.dmrid && g.tg == log.to.dmrid; });
	const bool begins = EDataBurst::preamble == info.kind || (EDataBurst::header == info.kind && !info.response);
	if ( !client || !log.from.dmrid || !log.to.dmrid || (m_GroupsIn.end() == it && !begins) || (begins && info.dst != log.to.dmrid) )
	{
		g_Reflector.ReleaseClients();
		return;
	}
	if ( m_GroupsIn.end() == it )
	{
		m_GroupsIn.push_back({ client, slot, log.from.dmrid, log.to.dmrid, log });
		it = std::prev(m_GroupsIn.end());
	}
	it->time.start();
	// its slot is not taken: a position is no reason to end what the slot is busy with
	SGroupText text;
	bool goes = false;
	if ( DMR_DT_CSBK != dataType && it->data.Add(dataType, burst) )
	{
		// the packet has ended, and with it the transmission
		SDmrText read;
		const auto error = it->data.Error();
		const auto format = (EDmrDataError::none == error) ? DecodeDmrText(it->data.Get(), read) : EDmrTextFormat::unknown;
		const auto header = CrackHeader(Buffer, 0, ' ');
		text = { log.from, GroupTextModule(*client, slot, log.to.dmrid), read.utf8, SDmrFormat(format, read.radioPort, read.port), client };
		const char *no = nullptr;
		if ( ' ' == text.module )
			no = "the hotspot or repeater is not on a module with this talkgroup";
		else if ( EDmrDataError::manufacturer == error )
			no = "encrypted";
		else if ( EDmrDataError::crc == error || EDmrDataError::incomplete == error )
			no = "damaged";
		else if ( EDmrTextFormat::unknown == format )
			no = "not a text";
		else if ( read.isAck || read.utf8.empty() )
			no = "no text in it";
		else if ( !g_GateKeeper.MayTransmit(header->GetMyCallsign(), client->GetIp(), m_ProtocolType, text.module, false)
			|| CAccess::EAnswer::yes != g_Access.MayTalk(header->GetMyCallsign(), *client, text.module) )
			no = "the station may not transmit";
		if ( ' ' != text.module )
			log.target = std::string("module ") + text.module;
		if ( no )
			log.Drop(no);
		else
		{
			Heard(*header, *client, slot);
			log.SetCharacters(text.utf8);
			log.Write("taken");
			goes = true;
		}
		m_GroupsIn.erase(it);
	}
	g_Reflector.ReleaseClients();
	if ( goes )
		SpreadGroupText(text);
}

void CDmrPrivateProtocol::DeliverGroupText(const SGroupText &text)
{
	const auto format = (EDmrTextFormat::unknown == text.format) ? g_Private.TextFormatFor(0) : text.format;
	const auto parts = SplitDmrText(text.utf8, kDmrTextUnits);
	g_Reflector.GetClients();
	for ( const auto &client : g_Reflector.GetLockedClients().OfProtocol(m_ProtocolType) )
	{
		uint8_t slot = 0;
		const uint32_t tg = (client == text.source) ? 0 : GroupTextTG(*client, text.module, slot);
		if ( !tg )
			continue;
		for ( const auto &part : parts )
		{
			SDmrMessage msg;
			if ( EncodeDmrText(format, part, text.from.dmrid, tg, ++m_GroupNumber, msg, true) )
				m_GroupsOut.push_back({ client, slot, text.from.dmrid, tg, CPrivateCalls::PairOf("group", std::to_string(m_Rng())),
					PrivateStreamId(nullptr, uint32_t(m_Rng()) | 1), EncodeDmrMessage(msg, 1, 1) });
		}
	}
	g_Reflector.ReleaseClients();
}

void CDmrPrivateProtocol::CheckGroupTexts(void)
{
	for ( auto it = m_GroupsIn.begin(); it != m_GroupsIn.end(); )
		if ( it->time.time() > STREAM_TIMEOUT )
		{
			it->log.Drop("blocks are missing");
			it = m_GroupsIn.erase(it);
		}
		else
			it++;
	const auto now = DmrClock::now();
	if ( std::none_of(m_GroupsOut.begin(), m_GroupsOut.end(), [&](const SGroupOut &g) { return g.due <= now; }) )
		return;
	std::vector<std::pair<CBuffer, std::shared_ptr<CClient>>> out;
	g_Reflector.GetClients();
	const auto over = [&](SGroupOut &g) {
		if ( g.due > now )
			return false;
		if ( !g_Reflector.GetLockedClients().IsClient(g.client) || !AreMessagesOn() )
			return true;
		if ( !TakePrivateSlot(*g.client, g.slot, kPrivateData, g.pair, false) )
		{
			const bool gone = g.next || g.time.time() > DMR_GROUP_TEXT_WAIT;
			if ( gone )
				std::cout << LogName() << ": a text to TG" << g.tg << " did not reach " << g.client->GetCallsign() << ", its timeslot is busy" << std::endl;
			g.due = now + std::chrono::milliseconds(200);
			return gone;
		}
		const auto &burst = g.bursts[g.next];
		out.emplace_back(DataPacket(g.src, g.tg, g.slot, g.streamId, uint8_t(g.next), burst.dataType, burst.data, false), g.client);
		g.due = now + kDmrBurstTime;
		if ( ++g.next < g.bursts.size() )
			return false;
		if ( auto *owner = SlotOwner(*g.client, g.slot) )
			owner->Set(' ');
		return true;
	};
	m_GroupsOut.erase(std::remove_if(m_GroupsOut.begin(), m_GroupsOut.end(), over), m_GroupsOut.end());
	g_Reflector.ReleaseClients();
	for ( auto &o : out )
		SendPrivate(o.first, *o.second);
}

////////////////////////////////////////////////////////////////////////////////////////
// positions to a number of [APRS], from the protocol's own stations. Never in the log

// true: it is read. With the clients locked
bool CDmrPrivateProtocol::OpenAprs(SMessage &m, const CBuffer &Buffer)
{
	if ( !AdmitMessage(m, Buffer) )
		return false;
	if ( const char *why = CPrivateCalls::MayNotTalk({ m.src, "" }, *m.source) )
	{
		m.log.Drop(why);
		return false;
	}
	m.pair = CPrivateCalls::PairOf(std::to_string(m.src), std::to_string(m.dst));
	m.log.target = "APRS";
	return true;
}

// what urfd does not take goes on as it came, as if the number was not one of [APRS]. False: it goes nowhere
bool CDmrPrivateProtocol::PassAprs(SMessage &m, const CBuffer &Buffer, std::vector<SHeldBurst> held)
{
	m.aprs = false;
	m.log.target = "?";
	if ( (m.route = OpenMessage(m, Buffer)) )
	{
		PassHeld(m, std::move(held));
		return true;
	}
	m.over = true;
	m.held.clear();
	return false;
}

// a whole packet, with the clients locked
void CDmrPrivateProtocol::ReadAprs(SMessage &m, const CBuffer &Buffer, SExchange &e, EDmrGot got, std::vector<SHeldBurst> held)
{
	m.failed = SMessage::EFailed::none;
	m.again = false;
	m.why.clear();
	e.side = m.log.target;
	e.dmr = true;
	const auto now = DmrClock::now();
	const std::string callsign = CCallsign("", m.src).GetBase();
	SDmrDatagram datagram;
	if ( EDmrGot::unknown == got )
	{
		// nothing else goes on: a position may be in it
		const bool location = EDmrDataError::none == m.data.Error() && DecodeDmrDatagram(m.data.Get(), datagram)
			&& (kDmrRegistrationPort == datagram.to || kDmrPositionPort == datagram.to);
		if ( location && !callsign.empty() )
			return TakeLocation(m, e, datagram);
		m.over = true;
		m.log.size = DmrKind(m.data);
		m.log.Drop(location ? "the ID has no callsign" : "neither a position nor a text");
		return;
	}

	const std::string text = e.x.Text().utf8;
	if ( auto answer = g_Reflector.GetAprs().Command(m.src, callsign, text) )
	{
		if ( callsign.empty() )
			answer = "Your DMR ID has no callsign here, nothing goes to APRS";
		// the radio sends one again whose acknowledgement it did not get: one answer is enough
		if ( EDmrGot::text == got )
			e.x.Accept(now);
		m.over = m.handed = true;
		if ( EDmrGot::text == got || *answer != e.answer )
			AnswerAprs(m, e, *answer);
		e.answer = *answer;
		m_NextAprs = now;
		return;
	}
	if ( EDmrGot::repeat == got )
	{
		m.over = m.handed = true;	// of one that went to APRS or was answered with the commands
		return;
	}
	m.log.SetCharacters(text);
	if ( const auto answer = callsign.empty() ? std::nullopt : g_Reflector.GetAprs().Message(m.src, callsign, text) )
	{
		e.x.Accept(now);
		m.over = m.handed = true;
		AprsRadio(e);	// the answers come to it
		if ( answer->empty() )
			m.log.Write("taken");
		else
			AnswerAprs(m, e, *answer);
		e.answer = *answer;
		m_NextAprs = now;
		return;
	}
	if ( !PassAprs(m, Buffer, std::move(held)) && 0 == m.log.dropped.compare(0, 13, "not reachable") )
	{
		e.x.Accept(now);
		m.handed = true;
		AnswerAprs(m, e, CAprsStations::Help());
	}
}

// a registration, a position or an answer to what urfd asked for
void CDmrPrivateProtocol::TakeLocation(SMessage &m, SExchange &e, const SDmrDatagram &datagram)
{
	const auto now = DmrClock::now();
	e.x.Acknowledge();
	m.quiet = true;
	auto *r = FindAprsRadio(e);
	const auto radio = [&]() -> SAprsRadio & { return AprsRadio(e); };
	if ( kDmrRegistrationPort == datagram.to )
	{
		switch ( DecodeDmrRegistration(datagram.data) )
		{
		case EDmrRegistration::on:
			if ( radio().x.Registered(now) )
				LogAprs(radio(), "registered");
			break;
		case EDmrRegistration::off:
			radio().x.SwitchedOff();
			LogAprs(radio(), "signed off");
			break;
		case EDmrRegistration::none: break;
		}
		return;
	}
	if ( r )
	{
		const size_t hash = std::hash<std::string>()(std::string(datagram.data.begin(), datagram.data.end()));
		// a Motorola R7 repeats what was acknowledged 4 to 10 s later, more when the channel is busy. A refusal
		// that counted twice would have it asked once more than needed
		const bool again = hash == r->last && now - r->lastTime < std::chrono::seconds(30);
		r->last = hash;
		r->lastTime = now;
		if ( again )
			return;
	}
	SDmrLocation location;
	if ( !DecodeDmrLocation(datagram.data, location) )
		return;
	if ( kDmrLocationRequest == location.request )
	{
		if ( SDmrLocation::EType::report == location.type )
			radio().x.Reported();
		else if ( location.result && !IsDmrNoPosition(location.result) && r )
		{
			std::ostringstream code;
			code << " (code " << std::hex << location.result << ")";
			LogAprs(*r, (r->x.Refused() ? "still has an earlier request, asked anew" : "refuses to report its position") + code.str());
		}
	}
	if ( location.position )
	{
		g_Reflector.GetAprs().Report(e.radio, *location.position, CPrivateCalls::SideName(*e.client));
		if ( auto *known = FindAprsRadio(e) )
			known->noPlace = false;
	}
	else if ( IsDmrNoPosition(location.result) || (SDmrLocation::EType::report == location.type && location.result) )
		if ( auto *known = FindAprsRadio(e); known && !known->noPlace )
		{
			known->noPlace = true;
			LogAprs(*known, "has no position yet (GPS)");
		}
}

void CDmrPrivateProtocol::LogAprs(const SAprsRadio &r, const std::string &what)
{
	std::cout << "APRS: " << CCallsign("", r.radio).GetBase() << " (" << r.radio << ") on " << CPrivateCalls::SideName(*r.client) << " at " << r.station << ": " << what << std::endl;
}

// a text from the number to the radio, behind those that wait
void CDmrPrivateProtocol::AnswerAprs(const SMessage &m, SExchange &e, const std::string &utf8)
{
	SPrivateLog log { "Private message", "APRS", { m.dst, "" }, { m.src, "" } };
	log.target = CPrivateCalls::SideName(*m.source);
	log.SetCharacters(utf8);
	const SPrivateText text { nullptr, log, utf8 };
	if ( e.texts.size() < kMaxTexts )
		e.texts.push_back(text);
	else
		text.Drop("too many messages wait");
}

// the radio of this exchange, a new one if it was not known there
CDmrPrivateProtocol::SAprsRadio &CDmrPrivateProtocol::AprsRadio(const SExchange &e)
{
	auto *r = FindAprsRadio(e);
	// at another place before, or heard by two hotspots: what it was asked for still holds
	unsigned interval = 0;
	for ( const auto &o : m_AprsRadios )
		if ( o.radio == e.radio && &o != r )
			interval = o.x.Interval();
	m_AprsRadios.erase(std::remove_if(m_AprsRadios.begin(), m_AprsRadios.end(), [&](const SAprsRadio &o) { return o.radio == e.radio && &o != r; }), m_AprsRadios.end());
	r = FindAprsRadio(e);
	if ( !r )
	{
		m_AprsRadios.push_back({ e.client, e.slot, e.radio, e.station, e.pair, CAprsRadio(interval) });
		r = &m_AprsRadios.back();
	}
	m_NextAprs = DmrClock::now();
	return *r;
}

CDmrPrivateProtocol::SAprsRadio *CDmrPrivateProtocol::FindAprsRadio(const SExchange &e)
{
	const auto it = std::find_if(m_AprsRadios.begin(), m_AprsRadios.end(), [&](const SAprsRadio &r) { return r.client == e.client && r.slot == e.slot && r.radio == e.radio && r.station == e.station; });
	return it == m_AprsRadios.end() ? nullptr : &*it;
}

// what could not go out
void CDmrPrivateProtocol::DropLocation(SExchange &e)
{
	e.location = false;
	if ( auto *r = FindAprsRadio(e) )
		r->x.Busy(DmrClock::now());
}

// what is due for the radios goes into their exchanges
void CDmrPrivateProtocol::CheckAprs(void)
{
	const auto now = DmrClock::now();
	if ( m_AprsRadios.empty() || now < m_NextAprs )
		return;
	m_NextAprs = now + std::chrono::seconds(1);
	g_Reflector.GetClients();
	m_AprsRadios.erase(std::remove_if(m_AprsRadios.begin(), m_AprsRadios.end(), [this](const SAprsRadio &r) {
		if ( g_Reflector.GetLockedClients().IsClient(r.client) )
			return false;
		g_Reflector.GetAprs().RadioGone(this, r.radio);
		return true;
	}), m_AprsRadios.end());
	std::vector<bool> free;		// the slot of each
	for ( const auto &r : m_AprsRadios )
		free.push_back(IsPrivateSlotFree(*r.client, r.slot, r.pair));
	g_Reflector.ReleaseClients();
	if ( !AreMessagesOn() )
		return;
	for ( size_t i = 0; i < m_AprsRadios.size(); i++ )
	{
		auto &r = m_AprsRadios[i];
		const auto *old = FindExchange(r.client, r.slot, r.radio, r.station);
		if ( old && old->IsActive() )
		{
			g_Reflector.GetAprs().NextMessage(this, r.radio, r.station, false);	// one that comes now waits for it
			continue;
		}
		if ( const auto message = g_Reflector.GetAprs().NextMessage(this, r.radio, r.station, free[i]) )
		{
			SPrivateLog log { "Private message", "APRS", { r.station, "" }, { r.radio, "" } };
			log.target = CPrivateCalls::SideName(*r.client);
			SPrivateText text { nullptr, log, message->from + ": " + message->text };
			text.log.SetCharacters(text.utf8);
			text.result = [key = message->key](ETextResult result, const std::string &) { g_Reflector.GetAprs().MessageDone(key, ETextResult::confirmed == result); };
			auto &e = GetExchange(r.client, r.slot, r.radio, r.station, r.pair);
			e.side = "APRS";
			e.dmr = true;
			e.texts.push_back(text);
			continue;
		}
		unsigned interval = 0;
		const bool on = g_Reflector.GetAprs().Asks(r.radio, r.station, interval);
		uint16_t port = kDmrPositionPort;
		DmrBytes data;
		switch ( r.x.Next(on, interval, now) )
		{
		case CAprsRadio::ESend::nothing:
			continue;
		case CAprsRadio::ESend::registered:
			port = kDmrRegistrationPort;
			data = EncodeRegistrationAck();
			break;
		case CAprsRadio::ESend::start:
			data = EncodeLocationStart(interval);
			break;
		case CAprsRadio::ESend::stop:
			data = EncodeLocationStop();
			break;
		}
		auto &e = GetExchange(r.client, r.slot, r.radio, r.station, r.pair);
		e.side = "APRS";
		e.dmr = e.location = true;
		e.x.SendData(port, data, now);
	}
}

// the line on the text to the radio when it has ended
void CDmrPrivateProtocol::EndText(SExchange &e, DmrClock::time_point now)
{
	const auto end = e.x.TextEnd(now);
	if ( !end )
		return;
	if ( e.location )
	{
		e.location = false;
		if ( auto *r = FindAprsRadio(e) )
		{
			const bool there = EDmrEnd::confirmed == *end;
			if ( CAprsRadio::ESend::start == r->x.Sending() )
				LogAprs(*r, there ? "reports its position every " + std::to_string(r->x.Interval()) + " s" : "does not answer, nothing more until it is heard");
			else if ( CAprsRadio::ESend::stop == r->x.Sending() && there )
				LogAprs(*r, "was asked to stop its reports");
			r->x.Ended(*end, now);
		}
		return;
	}
	const auto &text = e.texts.front();
	// the parts behind one that is not confirmed do not go out
	const auto part = (e.x.Parts() > 1) ? "part " + std::to_string(e.x.Part()) + " of " + std::to_string(e.x.Parts()) : std::string();
	if ( EDmrEnd::confirmed == *end )
		text.Deliver("delivered, the radio confirmed it", ETextResult::confirmed);
	else if ( EDmrEnd::refused == *end )
		text.Drop("the radio refused " + (part.empty() ? "it" : part));
	else
		text.Deliver(part + (part.empty() ? "" : " ") + "sent " + std::to_string(kDmrTries) + " times, the radio did not confirm it", ETextResult::unconfirmed);
	e.texts.pop_front();
}

// what is due of an exchange, with the clients locked
void CDmrPrivateProtocol::RunExchange(SExchange &e, std::vector<std::pair<CBuffer, std::shared_ptr<CClient>>> &out)
{
	const auto now = DmrClock::now();
	if ( e.handed && SPrivateText::waiting != *e.handed )
	{
		if ( SPrivateText::delivered == *e.handed )
			e.x.Accept(now);
		e.handed = nullptr;
	}
	EndText(e, now);
	const auto *owner = SlotOwner(*e.client, e.slot);
	if ( e.MayWait(KeepsSlotForAnswer()) && owner && owner->IsOfAnother(kPrivateData, e.pair) && AreMessagesOn() && g_Reflector.GetLockedClients().IsClient(e.client) )
	{
		// another call has the slot
		auto &text = e.texts.front();
		if ( !text.wait )
			text.wait.emplace();
		if ( text.wait->time() >= DMR_TEXT_WAIT )
		{
			text.Drop("busy for " + std::to_string(DMR_TEXT_WAIT) + " s");
			e.texts.pop_front();
			e.x.Stop();
		}
		// one that went out stays where its confirmation comes
		else if ( const auto route = e.x.IsBusy() ? nullptr : g_Private.MoveToFreeSlot(*text.route) )
		{
			auto moved = text;
			moved.route = route;
			moved.log.target = CPrivateCalls::SideName(*route->target);
			if ( route->protocol->PushText(moved) )	// also to this one: DeliverText adds an exchange
				e.texts.pop_front();
		}
		return;
	}
	if ( !e.x.HasText() && !e.texts.empty() )
	{
		if ( !e.x.Send(g_Private.TextFormatFor(e.radio), e.texts.front().utf8, now) )
		{
			e.texts.front().Drop("no text in it");
			e.texts.pop_front();
		}
	}
	if ( !e.x.IsBusy() )
		return;

	const bool leaves = e.x.IsWaiting() && !KeepsSlotForAnswer();
	const char *why = nullptr;
	if ( !AreMessagesOn() )
		why = "messages were switched off";
	else if ( !g_Reflector.GetLockedClients().IsClient(e.client) )
		why = "the called station's client is gone";
	else if ( !leaves && owner && owner->IsOfAnother(kPrivateData, e.pair) )
		// a slot that is kept can only be taken by the client's own call
		why = (KeepsSlotForAnswer() || owner->talking) ? "the called station talks itself" : "busy";
	if ( why )
	{
		// what was read stays known, the radio may repeat it
		for ( const auto &text : e.texts )
			text.Drop(why);
		e.texts.clear();
		if ( e.location )
			DropLocation(e);
		e.x.Stop();
		return;
	}
	if ( leaves )
		return;
	// it is held also while nothing is due. Not free: the radio sends, its answer most likely
	SDmrBurst burst;
	bool first = false;
	if ( !TakePrivateSlot(*e.client, e.slot, kPrivateData, e.pair, false) || !e.x.NextBurst(now, burst, first) )
		return;
	if ( first )
	{
		if ( !e.texts.empty() )
			e.texts.front().wait.reset();
		e.streamId = PrivateStreamId(nullptr, uint32_t(m_Rng()) | 1);	// never 0
		e.seq = 0;
	}
	out.emplace_back(DataPacket(e.station, e.radio, e.slot, e.streamId, e.seq++, burst.dataType, burst.data), e.client);
}

// a burst goes out when it is due
int CDmrPrivateProtocol::WaitTime(void) const
{
	int wait = CProtocol::WaitTime();
	const auto now = DmrClock::now();
	for ( const auto &e : m_Exchanges )
	{
		if ( !e.IsActive() )
			continue;
		wait = std::min(wait, PROTOCOL_TICK);
		if ( e.x.NextTime() > now )
			wait = std::min(wait, 1 + int(std::chrono::duration_cast<std::chrono::milliseconds>(e.x.NextTime() - now).count()));
	}
	for ( const auto &g : m_GroupsOut )
		wait = std::min(wait, g.due > now ? 1 + int(std::chrono::duration_cast<std::chrono::milliseconds>(g.due - now).count()) : 0);
	for ( const auto &m : m_Messages )
		if ( !m.passed.empty() && !IsBehind(m) )
			wait = std::min(wait, m.nextPassed > now ? 1 + int(std::chrono::duration_cast<std::chrono::milliseconds>(m.nextPassed - now).count()) : 0);
	return wait;
}

////////////////////////////////////////////////////////////////////////////////////////
// packet decoding helpers

bool CDmrPrivateProtocol::IsDmrd(const CBuffer &Buffer)
{
	uint8_t tag[] = { 'D','M','R','D' };

	return (Buffer.size() == 55) && (Buffer.Compare(tag, sizeof(tag)) == 0);
}

std::unique_ptr<CDvHeaderPacket> CDmrPrivateProtocol::CrackHeader(const CBuffer &Buffer, uint16_t sid, char module) const
{
	const uint32_t uiSrcId = MAKEDWORD(MAKEWORD(Buffer.data()[7],Buffer.data()[6]),MAKEWORD(Buffer.data()[5],0));
	const uint32_t uiRptrId = MAKEDWORD(MAKEWORD(Buffer.data()[14],Buffer.data()[13]),MAKEWORD(Buffer.data()[12],Buffer.data()[11]));
	CCallsign rpt2 = m_ReflectorCallsign;
	rpt2.SetCSModule(module);
	// extended DMR IDs resolved to the base one, for the callsign lookup
	return std::unique_ptr<CDvHeaderPacket>(new CDvHeaderPacket(ResolveBaseId(uiSrcId), CCallsign("CQCQCQ"), CCallsign("", ResolveBaseId(uiRptrId)), rpt2, sid, 0, 0));
}

bool CDmrPrivateProtocol::CrackVoiceBurst(const CBuffer &Buffer, uint16_t sid, std::array<std::unique_ptr<CDvFramePacket>, 3> &frames)
{
	const uint8_t uiVoiceSeq = (Buffer.data()[15] & 0x0F);
	uint8_t dmrframe[33];
	uint8_t dmr3ambe[27];
	uint8_t dmrambe[9];
	uint8_t dmrsync[7];
	// get the 33 bytes ambe
	memcpy(dmrframe, &(Buffer.data()[20]), 33);
	// extract the 3 ambe frames
	memcpy(dmr3ambe, dmrframe, 14);
	dmr3ambe[13] &= 0xF0;
	dmr3ambe[13] |= (dmrframe[19] & 0x0F);
	memcpy(&dmr3ambe[14], &dmrframe[20], 13);
	// extract sync
	dmrsync[0] = dmrframe[13] & 0x0F;
	memcpy(&dmrsync[1], &dmrframe[14], 5);
	dmrsync[6] = dmrframe[19] & 0xF0;

	// and create 3 dv frames
	// frame1
	memcpy(dmrambe, &dmr3ambe[0], 9);
	frames[0] = std::unique_ptr<CDvFramePacket>(new CDvFramePacket(dmrambe, dmrsync, sid, uiVoiceSeq, 1, false));

	// frame2
	memcpy(dmrambe, &dmr3ambe[9], 9);
	frames[1] = std::unique_ptr<CDvFramePacket>(new CDvFramePacket(dmrambe, dmrsync, sid, uiVoiceSeq, 2, false));

	// frame3
	memcpy(dmrambe, &dmr3ambe[18], 9);
	frames[2] = std::unique_ptr<CDvFramePacket>(new CDvFramePacket(dmrambe, dmrsync, sid, uiVoiceSeq, 3, false));
	return std::all_of(dmr3ambe, dmr3ambe + sizeof(dmr3ambe), [](uint8_t b) { return b == 0; });
}

bool CDmrPrivateProtocol::IsDataSync(const CBuffer &Buffer, uint8_t *dmrsync)
{
	// extract sync
	dmrsync[0] = Buffer.data()[33] & 0x0F;
	memcpy(&dmrsync[1], &Buffer.data()[34], 5);
	dmrsync[6] = Buffer.data()[39] & 0xF0;
	// and check
	return (memcmp(dmrsync, g_DmrSyncMSData, sizeof(g_DmrSyncMSData)) == 0) ||
			(memcmp(dmrsync, g_DmrSyncBSData, sizeof(g_DmrSyncBSData)) == 0);
}

bool CDmrPrivateProtocol::IsValidDvLastFramePacket(const CBuffer &Buffer, std::unique_ptr<CDvFramePacket> &frame, uint8_t callType, uint16_t sid)
{
	uint8_t tag[] = { 'D','M','R','D' };

	if ( (Buffer.size() == 55) && (Buffer.Compare(tag, sizeof(tag)) == 0) )
	{
		// frame details
		uint8_t uiFrameType = (Buffer.data()[15] & 0x30) >> 4;
		uint8_t uiSlot = (Buffer.data()[15] & 0x80) ? DMR_SLOT2 : DMR_SLOT1;
		uint8_t uiCallType = (Buffer.data()[15] & 0x40) ? DMR_PRIVATE_CALL : DMR_GROUP_CALL;
		uint8_t uiSlotType = Buffer.data()[15] & 0x0F;
		// a private one's only for OnPrivatePacketIn: link commands never open a stream, so their terminator has none to close
		if ( (uiFrameType == DMRMMDVM_FRAMETYPE_DATASYNC) &&
				(uiSlotType == MMDVM_SLOTTYPE_TERMINATOR) &&
				(uiCallType == callType) )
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
				//uint32_t uiSrcId = MAKEDWORD(MAKEWORD(Buffer.data()[7],Buffer.data()[6]),MAKEWORD(Buffer.data()[5],0));
				//uint32_t uiDstId = MAKEDWORD(MAKEWORD(Buffer.data()[10],Buffer.data()[9]),MAKEWORD(Buffer.data()[8],0));
				//uint32_t uiRptrId = MAKEDWORD(MAKEWORD(Buffer.data()[14],Buffer.data()[13]),MAKEWORD(Buffer.data()[12],Buffer.data()[11]));
				//uint8_t uiVoiceSeq = (Buffer.data()[15] & 0x0F);
				uint16_t uiStreamId = sid ? sid : DmrdStreamId(Buffer, uiSlot);

				// the last frame: AMBE+2 silence (72 zero bits would decode as voice)
				uint8_t ambe[9];
				memcpy(ambe, AMBE72_SILENCE, sizeof(ambe));


				// and packet
				frame = std::unique_ptr<CDvFramePacket>(new CDvFramePacket(ambe, dmrsync, uiStreamId, 0, 0, true));
				if (frame)
					return true;
			}
		}
	}
	return false;
}

// The DMRD stream id has 32 bits, urfd's have 16: fold it, with the slot, so
// the calls on the two slots of a dual slot hotspot get streams of their own
uint16_t CDmrPrivateProtocol::DmrdStreamId(const CBuffer &Buffer, uint8_t slot)
{
	const uint8_t *sid = Buffer.data() + 16;
	uint16_t id = (uint16_t)(((sid[0] ^ sid[2]) << 8) | (sid[1] ^ sid[3]));
	if ( slot == DMR_SLOT2 )
		id ^= 0x8000;
	// OpenStream refuses a stream id of 0
	return (id != 0) ? id : 1;
}

void CDmrPrivateProtocol::RefreshOwnCall(const CBuffer &Buffer, const CIp &Ip)
{
	// a voice packet of the hotspot's own open call keeps its slot (the hang
	// time counts from its last packet)
	if ( !IsDmrd(Buffer) )
		return;
	const uint8_t slot = (Buffer.data()[15] & 0x80) ? DMR_SLOT2 : DMR_SLOT1;
	auto stream = GetStream(DmrdStreamId(Buffer, slot), &Ip);
	if ( !stream )
		return;
	const char mod = stream->GetModule();
	g_Reflector.GetClients();
	if ( const auto client = ClientAt(Ip) )
	{
		auto *owner = SlotOwner(*client, slot);
		if ( owner && owner->mod == mod )
		{
			owner->Set(mod);
			// the end of a private call: its partner may answer at once
			if ( (Buffer.data()[15] & 0x3F) == ((DMRMMDVM_FRAMETYPE_DATASYNC << 4) | MMDVM_SLOTTYPE_TERMINATOR) )
				owner->talking = false;
		}
	}
	g_Reflector.ReleaseClients();
}

////////////////////////////////////////////////////////////////////////////////////////
// packet encoding helpers

void CDmrPrivateProtocol::StartCache(CDmrmmdvmStreamCacheItem &cache, const CDvHeaderPacket &header)
{
	cache.m_dvHeader = CDvHeaderPacket(header);
	cache.m_uiSeqId = 0;
	// the talker alias, as BrandMeister sets it: callsign and first name
	cache.m_TalkerAlias = CDmrEmbeddedLC::TalkerAlias(TalkerAliasText(cache.m_dvHeader.GetMyCallsign()));
	cache.m_uiSuperframe = 0;
	cache.m_uiTAIndex = 0;
	cache.m_bEmbeddedReady = false;
	cache.m_SourceTA = CDmrTalkerAliasIn();
}

bool CDmrPrivateProtocol::EncodeBurst(CDmrmmdvmStreamCacheItem &cache, const CPacket &packet, CBuffer *out, uint32_t fallbackId)
{
	const auto &frame = static_cast<const CDvFramePacket &>(packet);
	switch ( frame.GetDmrPacketSubid() )
	{
	case 1:
		cache.m_dvFrame0 = CDvFramePacket(frame);
		break;
	case 2:
		cache.m_dvFrame1 = CDvFramePacket(frame);
		break;
	case 3:
		EncodeMMDVMPacket(cache.m_dvHeader, cache.m_dvFrame0, cache.m_dvFrame1, frame, cache.m_uiSeqId, out, fallbackId);
		TakeSourceTalkerAlias(cache);
		AddEmbeddedLC(cache, cache.m_dvFrame0.GetDmrPacketId(), *out);
		cache.m_uiSeqId = (cache.m_uiSeqId + 1) & 0xFF;
		return true;
	default:
		break;
	}
	return false;
}

bool CDmrPrivateProtocol::EncodeMMDVMHeaderPacket(const CDvHeaderPacket &Packet, uint8_t seqid, CBuffer *Buffer, uint32_t uiDstId, uint32_t fallbackId, bool unit)
{
	uint8_t tag[] = { 'D','M','R','D' };

	Buffer->Set(tag, sizeof(tag));

	// DMR header
	// uiSeqId
	Buffer->Append((uint8_t)seqid);
	// uiSrcId
	uint32_t uiSrcId = Packet.GetMyCallsign().GetDmrid();
	if (uiSrcId == 0)
		uiSrcId = fallbackId;
	AppendDmrIdToBuffer(Buffer, uiSrcId);
	// uiDstId
	AppendDmrIdToBuffer(Buffer, uiDstId);
	// uiRptrId
	uint32_t uiRptrId = Packet.GetRpt1Callsign().GetDmrid();
	AppendDmrRptrIdToBuffer(Buffer, uiRptrId);
	// uiBitField, the slot: AddressTo
	uint8_t uiBitField =
		(DMRMMDVM_FRAMETYPE_DATASYNC << 4) |
		MMDVM_SLOTTYPE_HEADER;
	Buffer->Append((uint8_t)uiBitField);
	// uiStreamId
	uint32_t uiStreamId = Packet.GetStreamId();
	Buffer->Append((uint32_t)uiStreamId);

	// Payload
	AppendVoiceLCToBuffer(Buffer, uiSrcId, uiDstId, unit);

	// BER
	Buffer->Append((uint8_t)0);

	// RSSI
	Buffer->Append((uint8_t)0);

	// done
	return true;
}

void CDmrPrivateProtocol::EncodeMMDVMPacket(const CDvHeaderPacket &Header, const CDvFramePacket &DvFrame0, const CDvFramePacket &DvFrame1, const CDvFramePacket &DvFrame2, uint8_t seqid, CBuffer *Buffer, uint32_t fallbackId)
{
	uint8_t tag[] = { 'D','M','R','D' };
	Buffer->Set(tag, sizeof(tag));
	// DMR header
	// uiSeqId
	Buffer->Append((uint8_t)seqid);
	// uiSrcId
	uint32_t uiSrcId = Header.GetMyCallsign().GetDmrid();

    if(uiSrcId == 0){
		uiSrcId = DvFrame0.GetMyCallsign().GetDmrid();
	}
	if(uiSrcId == 0){
		uiSrcId = DvFrame1.GetMyCallsign().GetDmrid();
	}
	if(uiSrcId == 0){
		uiSrcId = DvFrame2.GetMyCallsign().GetDmrid();
	}
	if(uiSrcId == 0){
		uiSrcId = fallbackId;
	}

	AppendDmrIdToBuffer(Buffer, uiSrcId);
	// uiDstId: AddressTo
	AppendDmrIdToBuffer(Buffer, 0);
	// uiRptrId
	uint32_t uiRptrId = Header.GetRpt1Callsign().GetDmrid();
	AppendDmrRptrIdToBuffer(Buffer, uiRptrId);
	// uiBitField, the slot: AddressTo
	uint8_t uiBitField = 0;
	if ( DvFrame0.GetDmrPacketId() == 0 )
	{
		uiBitField |= (DMRMMDVM_FRAMETYPE_VOICESYNC << 4);
	}
	else
	{
		uiBitField |= (DMRMMDVM_FRAMETYPE_VOICE << 4);
	}
	uiBitField |= (DvFrame0.GetDmrPacketId() & 0x0F);
	Buffer->Append((uint8_t)uiBitField);

	// uiStreamId
	uint32_t uiStreamId = Header.GetStreamId();
	Buffer->Append((uint32_t)uiStreamId);

	// Payload
	// frame0
	Buffer->ReplaceAt(20, DvFrame0.GetCodecData(ECodecType::dmr), 9);
	// 1/2 frame1
	Buffer->ReplaceAt(29, DvFrame1.GetCodecData(ECodecType::dmr), 5);
	Buffer->ReplaceAt(33, (uint8_t)(Buffer->at(33) & 0xF0));
	// 1/2 frame1
	Buffer->ReplaceAt(39, DvFrame1.GetCodecData(ECodecType::dmr)+4, 5);
	Buffer->ReplaceAt(39, (uint8_t)(Buffer->at(39) & 0x0F));
	// frame2
	Buffer->ReplaceAt(44, DvFrame2.GetCodecData(ECodecType::dmr), 9);

	// sync or embedded signaling
	ReplaceEMBInBuffer(Buffer, DvFrame0.GetDmrPacketId());

	// debug
	//CBuffer dump;
	//dump.Set(&(Buffer->data()[33]), 7);
	//dump.DebugDump(g_Reflector.m_DebugFile);

	// BER
	Buffer->Append((uint8_t)0);

	// RSSI
	Buffer->Append((uint8_t)0);
}


void CDmrPrivateProtocol::EncodeLastMMDVMPacket(const CDvHeaderPacket &Packet, uint8_t seqid, CBuffer *Buffer, uint32_t uiDstId, uint32_t fallbackId, bool unit)
{
	uint8_t tag[] = { 'D','M','R','D' };

	Buffer->Set(tag, sizeof(tag));

	// DMR header
	// uiSeqId
	Buffer->Append((uint8_t)seqid);
	// uiSrcId
	uint32_t uiSrcId = Packet.GetMyCallsign().GetDmrid();
	if (uiSrcId == 0)
		uiSrcId = fallbackId;
	AppendDmrIdToBuffer(Buffer, uiSrcId);
	// uiDstId
	AppendDmrIdToBuffer(Buffer, uiDstId);
	// uiRptrId
	uint32_t uiRptrId = Packet.GetRpt1Callsign().GetDmrid();
	AppendDmrRptrIdToBuffer(Buffer, uiRptrId);
	// uiBitField, the slot: AddressTo
	uint8_t uiBitField =
		(DMRMMDVM_FRAMETYPE_DATASYNC << 4) |
		MMDVM_SLOTTYPE_TERMINATOR;
	Buffer->Append((uint8_t)uiBitField);
	// uiStreamId
	uint32_t uiStreamId = Packet.GetStreamId();
	Buffer->Append((uint32_t)uiStreamId);

	// Payload
	AppendTerminatorLCToBuffer(Buffer, uiSrcId, uiDstId, unit);

	// BER
	Buffer->Append((uint8_t)0);

	// RSSI
	Buffer->Append((uint8_t)0);
}

void CDmrPrivateProtocol::SetRepeaterId(CBuffer &out, uint32_t rptrId)
{
	out.data()[11] = (uint8_t)(rptrId >> 24);
	out.data()[12] = (uint8_t)(rptrId >> 16);
	out.data()[13] = (uint8_t)(rptrId >> 8);
	out.data()[14] = (uint8_t)(rptrId);
}

void CDmrPrivateProtocol::AddressTo(CBuffer &out, uint8_t slot, uint32_t dstId, uint32_t rptrId, bool unit)
{
	out.data()[8]  = (uint8_t)(dstId >> 16);
	out.data()[9]  = (uint8_t)(dstId >> 8);
	out.data()[10] = (uint8_t)(dstId);
	SetRepeaterId(out, rptrId);
	out.data()[15] = (out.data()[15] & 0x3F) | ((slot == DMR_SLOT2) ? 0x80 : 0x00) | (unit ? 0x40 : 0x00);
}

////////////////////////////////////////////////////////////////////////////////////////
// Buffer & LC helpers

std::array<uint8_t, 9> CDmrPrivateProtocol::VoiceLC(uint32_t uiSrcId, uint32_t uiDstId, bool unit)
{
	// FLCO 3 for unit to unit, 0 for a group. The service options (the third byte)
	// stay 0 on purpose: a reflector does not pass a single source's OVCM,
	// emergency or privacy on to every linked client
	return { (uint8_t)(unit ? 0x03 : 0x00), 0, 0,
		(uint8_t)(uiDstId >> 16), (uint8_t)(uiDstId >> 8), (uint8_t)uiDstId,
		(uint8_t)(uiSrcId >> 16), (uint8_t)(uiSrcId >> 8), (uint8_t)uiSrcId };
}

void CDmrPrivateProtocol::AppendVoiceLCToBuffer(CBuffer *buffer, uint32_t uiSrcId, uint32_t uiDstId, bool unit)
{
	uint8_t payload[33];

	// fill payload
	CBPTC19696 bptc;
	memset(payload, 0, sizeof(payload));
	// LC data
	uint8_t lc[12];
	{
		const auto voice = VoiceLC(uiSrcId, uiDstId, unit);
		memcpy(lc, voice.data(), voice.size());
		// parity
		uint8_t parity[4];
		CRS129::encode(lc, 9, parity);
		lc[9]  = parity[2] ^ DMR_VOICE_LC_HEADER_CRC_MASK;
		lc[10] = parity[1] ^ DMR_VOICE_LC_HEADER_CRC_MASK;
		lc[11] = parity[0] ^ DMR_VOICE_LC_HEADER_CRC_MASK;
	}
	// sync
	memcpy(payload+13, g_DmrSyncBSData, sizeof(g_DmrSyncBSData));
	// slot type
	{
		// slot type
		uint8_t slottype[3];
		memset(slottype, 0, sizeof(slottype));
		slottype[0]  = (DMRMMDVM_REFLECTOR_COLOUR << 4) & 0xF0;
		slottype[0] |= (DMR_DT_VOICE_LC_HEADER  << 0) & 0x0FU;
		CGolay2087::encode(slottype);
		payload[12U] = (payload[12U] & 0xC0U) | ((slottype[0U] >> 2) & 0x3FU);
		payload[13U] = (payload[13U] & 0x0FU) | ((slottype[0U] << 6) & 0xC0U) | ((slottype[1U] >> 2) & 0x30U);
		payload[19U] = (payload[19U] & 0xF0U) | ((slottype[1U] >> 2) & 0x0FU);
		payload[20U] = (payload[20U] & 0x03U) | ((slottype[1U] << 6) & 0xC0U) | ((slottype[2U] >> 2) & 0x3CU);

	}
	// and encode
	bptc.encode(lc, payload);

	// and append
	buffer->Append(payload, sizeof(payload));
}

void CDmrPrivateProtocol::AppendTerminatorLCToBuffer(CBuffer *buffer, uint32_t uiSrcId, uint32_t uiDstId, bool unit)
{
	uint8_t payload[33];

	// fill payload
	CBPTC19696 bptc;
	memset(payload, 0, sizeof(payload));
	// LC data
	uint8_t lc[12];
	{
		const auto voice = VoiceLC(uiSrcId, uiDstId, unit);
		memcpy(lc, voice.data(), voice.size());
		// parity
		uint8_t parity[4];
		CRS129::encode(lc, 9, parity);
		lc[9]  = parity[2] ^ DMR_TERMINATOR_WITH_LC_CRC_MASK;
		lc[10] = parity[1] ^ DMR_TERMINATOR_WITH_LC_CRC_MASK;
		lc[11] = parity[0] ^ DMR_TERMINATOR_WITH_LC_CRC_MASK;
	}
	// sync
	memcpy(payload+13, g_DmrSyncBSData, sizeof(g_DmrSyncBSData));
	// slot type
	{
		// slot type
		uint8_t slottype[3];
		memset(slottype, 0, sizeof(slottype));
		slottype[0]  = (DMRMMDVM_REFLECTOR_COLOUR << 4) & 0xF0;
		slottype[0] |= (DMR_DT_TERMINATOR_WITH_LC  << 0) & 0x0FU;
		CGolay2087::encode(slottype);
		payload[12U] = (payload[12U] & 0xC0U) | ((slottype[0U] >> 2) & 0x3FU);
		payload[13U] = (payload[13U] & 0x0FU) | ((slottype[0U] << 6) & 0xC0U) | ((slottype[1U] >> 2) & 0x30U);
		payload[19U] = (payload[19U] & 0xF0U) | ((slottype[1U] >> 2) & 0x0FU);
		payload[20U] = (payload[20U] & 0x03U) | ((slottype[1U] << 6) & 0xC0U) | ((slottype[2U] >> 2) & 0x3CU);
	}
	// and encode
	bptc.encode(lc, payload);

	// and append
	buffer->Append(payload, sizeof(payload));
}

// The talker alias is the same for every client, so it goes into the voice
// frame built once for all of them: at burst A the next of its LCs is encoded,
// bursts B-E carry it, F carries nothing.
// Every other superframe stays empty: MMDVMHost puts its own voice LC (with
// this client's TG and its OVCM setting) into a superframe without valid
// embedded data, which a radio needs for late entry. A private call goes to one
// client, its voice LC is known here: it goes out in turn with the talker alias
void CDmrPrivateProtocol::AddEmbeddedLC(CDmrmmdvmStreamCacheItem &cache, uint8_t uiDmrPacketId, CBuffer &buffer)
{
	if ( cache.m_TalkerAlias.empty() && !cache.m_bPrivate )
		return;
	if ( 0 == uiDmrPacketId )
	{
		// a private call begins with the voice LC
		const bool alias = ((cache.m_uiSuperframe++ % 2) == (cache.m_bPrivate ? 1U : 0U)) && !cache.m_TalkerAlias.empty();
		cache.m_bEmbeddedReady = alias || cache.m_bPrivate;
		if ( alias )
			cache.m_Embedded.Encode(cache.m_TalkerAlias[cache.m_uiTAIndex++ % cache.m_TalkerAlias.size()].data());
		else if ( cache.m_bPrivate )
			cache.m_Embedded.Encode(cache.m_VoiceLC.data());
	}
	else if ( cache.m_bEmbeddedReady && (uiDmrPacketId <= 4) )
	{
		// the EMB clears the embedded bits, so it goes first; LCSS: B first, E last
		const uint8_t lcss = (1 == uiDmrPacketId) ? 1 : ((4 == uiDmrPacketId) ? 2 : 3);
		ReplaceEMBInBuffer(&buffer, uiDmrPacketId, lcss);
		cache.m_Embedded.Fragment(uiDmrPacketId, buffer.data() + 20);
	}
}

// A DMR source's own talker alias (from BrandMeister or the radio) is kept
// in the frames: collect its LCs, and once all of them arrived send its text
// instead of ours, in our format: it may be 7 bit, ISO 8 bit or UTF-8, and a
// Motorola radio shows only UTF-16
void CDmrPrivateProtocol::TakeSourceTalkerAlias(CDmrmmdvmStreamCacheItem &cache)
{
	const auto &frame = cache.m_dvFrame0;
	if ( ECodecType::dmr != frame.GetCodecIn() )
		return;

	std::string text;
	if ( !cache.m_SourceTA.Collect(frame.GetDmrPacketId(), frame.GetDvSync(), text) )
		return;
	auto alias = CDmrEmbeddedLC::TalkerAlias(text);
	if ( alias.empty() || alias == cache.m_TalkerAlias )
		return;
	// start over with the header, so no block of ours is taken for one of it
	cache.m_TalkerAlias = std::move(alias);
	cache.m_uiTAIndex = 0;
}

// "CALLSIGN Firstname" from the DMR ID database, or the callsign alone
std::string CDmrPrivateProtocol::TalkerAliasText(const CCallsign &my)
{
	std::string text = my.GetBase();
	while ( !text.empty() && ' ' == text.back() )
		text.pop_back();
	// no alias for a source without a callsign: its ID says more
	if ( text.empty() || text == UNKNOWN_CALLSIGN )
		return {};

	g_LDid.Lock();
	// an ID only known from its talker alias is not in the database yet
	uint32_t dmrid = g_LDid.FindDmrid(my.GetKey());
	if ( 0 == dmrid )
		dmrid = my.GetDmrid();
	const std::string name = dmrid ? g_LDid.FindName(dmrid) : std::string();
	g_LDid.Unlock();
	const auto first = name.find_first_not_of(' ');
	if ( std::string::npos != first )
		text += " " + name.substr(first, name.find(' ', first) - first);
	return text;
}

void CDmrPrivateProtocol::ReplaceEMBInBuffer(CBuffer *buffer, uint8_t uiDmrPacketId, uint8_t lcss)
{
	// voice packet A ?
	if ( uiDmrPacketId == 0 )
	{
		// sync
		buffer->ReplaceAt(33, (uint8_t)(buffer->at(33) | (g_DmrSyncBSVoice[0] & 0x0F)));
		buffer->ReplaceAt(34, g_DmrSyncBSVoice+1, 5);
		buffer->ReplaceAt(39, (uint8_t)(buffer->at(39) | (g_DmrSyncBSVoice[6] & 0xF0)));
	}
	// voice packet B,C,D,E ?
	else if ( (uiDmrPacketId >= 1) && (uiDmrPacketId <= 4 ) )
	{
		// EMB LC
		uint8_t emb[2];
		emb[0]  = (DMRMMDVM_REFLECTOR_COLOUR << 4) & 0xF0;
		//emb[0] |= PI ? 0x08U : 0x00;
		emb[0] |= (lcss << 1) & 0x06;
		emb[1]  = 0x00;
		// encode
		CQR1676::encode(emb);
		// and append
		buffer->ReplaceAt(33, (uint8_t)((buffer->at(33) & 0xF0) | ((emb[0U] >> 4) & 0x0F)));
		buffer->ReplaceAt(34, (uint8_t)((emb[0U] << 4) & 0xF0));
		buffer->ReplaceAt(35, (uint8_t)0);
		buffer->ReplaceAt(36, (uint8_t)0);
		buffer->ReplaceAt(37, (uint8_t)0);
		buffer->ReplaceAt(38, (uint8_t)((emb[1U] >> 4) & 0x0F));
		buffer->ReplaceAt(39, (uint8_t)((buffer->at(39) & 0x0F) | ((emb[1U] << 4) & 0xF0)));
	}
	// voice packet F
	else
	{
		uint8_t emb[2];
		emb[0]  = (DMRMMDVM_REFLECTOR_COLOUR << 4) & 0xF0;
		//emb[0] |= PI ? 0x08U : 0x00;
		//emb[0] |= (LCSS << 1) & 0x06;
		emb[1]  = 0x00;
		// encode
		CQR1676::encode(emb);
		// and append
		buffer->ReplaceAt(33, (uint8_t)((buffer->at(33) & 0xF0) | ((emb[0U] >> 4) & 0x0F)));
		buffer->ReplaceAt(34, (uint8_t)((emb[0U] << 4) & 0xF0));
		buffer->ReplaceAt(35, (uint8_t)0);
		buffer->ReplaceAt(36, (uint8_t)0);
		buffer->ReplaceAt(37, (uint8_t)0);
		buffer->ReplaceAt(38, (uint8_t)((emb[1U] >> 4) & 0x0F));
		buffer->ReplaceAt(39, (uint8_t)((buffer->at(39) & 0x0F) | ((emb[1U] << 4) & 0xF0)));
	}
}

void CDmrPrivateProtocol::AppendDmrIdToBuffer(CBuffer *buffer, uint32_t id)
{
	buffer->Append((uint8_t)LOBYTE(HIWORD(id)));
	buffer->Append((uint8_t)HIBYTE(LOWORD(id)));
	buffer->Append((uint8_t)LOBYTE(LOWORD(id)));
}

void CDmrPrivateProtocol::AppendDmrRptrIdToBuffer(CBuffer *buffer, uint32_t id)
{
	buffer->Append((uint8_t)HIBYTE(HIWORD(id)));
	buffer->Append((uint8_t)LOBYTE(HIWORD(id)));
	buffer->Append((uint8_t)HIBYTE(LOWORD(id)));
	buffer->Append((uint8_t)LOBYTE(LOWORD(id)));
}
