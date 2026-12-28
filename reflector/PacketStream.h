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
#include <mutex>
#include "Timer.h"
#include "DVHeaderPacket.h"
#include "Client.h"
#include "CodecStream.h"
#include "DStarDprs.h"
#include "DMREmbeddedLC.h"
#include "PrivateCode.h"

////////////////////////////////////////////////////////////////////////////////////////

//#define STREAM_TIMEOUT      (0.600)
#define STREAM_TIMEOUT      (1.600)

////////////////////////////////////////////////////////////////////////////////////////
// class

// b0 of an AMBE+2 frame (9 bytes, DMR air order): below 120 a voice frame,
// 120-123 an erasure, 124-125 silence, 126-127 a tone
int Ambe2B0(const uint8_t *ambe2);

class CPacketStream
{
public:
	CPacketStream(char module);
	bool InitCodecStream();

	// open / close
	// echo: the playback of a recording, which already carries every codec
	// target: the only codec the transcoder makes of it (STCPacket::codec_out), none for all
	bool OpenPacketStream(const CDvHeaderPacket &, std::shared_ptr<CClient>, bool echo = false, ECodecType target = ECodecType::none);
	void ClosePacketStream(void);
	// a silent last frame, for a stream that ends without one (timeout, or lost in
	// the transcoder); nothing if its last packet is in the output queue
	void PushEndPacket(void);

	// push & pop
	// from the transcoder
	void ReturnPacket(std::unique_ptr<CPacket> p);
	void Push(std::unique_ptr<CPacket> packet);
	void Tickle(void)                               { m_LastPacketTime.start(); }

	// get
	// read by other protocols' threads while the stream opens and closes
	std::shared_ptr<CClient> GetOwnerClient(void)   { return std::atomic_load(&m_OwnerClient); }
	const CIp       *GetOwnerIp(void);
	// opened by a peer reflector (URF, XLX, DCS or M17 interlink)
	bool             IsFromPeer(void)               { const auto c = GetOwnerClient(); return c && c->IsPeer(); }
	bool             IsExpired(void) const          { return (m_LastPacketTime.time() > STREAM_TIMEOUT); }
	// longer than [Modules] MaxTx allows (an echo playback has no limit)
	bool             IsOverMaxTx(void) const        { return m_uiMaxTx && !m_bEcho && m_OpenTime.time() >= m_uiMaxTx; }
	unsigned         GetMaxTx(void) const           { return m_uiMaxTx; }
	// its protocol ends it at the next check, as one over MaxTx (a private call whose
	// target is gone); from any thread
	void             Cut(void)                      { m_bCut = true; }
	bool             IsCut(void) const              { return m_bCut; }
	double           GetIdleSeconds(void) const     { return m_LastPacketTime.time(); }	// since its last packet
	// its last packet has been routed to the protocols
	bool             IsEnded(void) const            { return m_bLastRouted; }
	void             SetLastRouted(uint16_t sid)    { if (m_bOpen && sid == m_uiStreamId) m_bLastRouted = true; }
	// the echo module plays a recording back
	bool             IsEchoPlayback(void) const     { return m_bEcho; }
	bool             IsOpen(void) const             { return m_bOpen; }
	uint16_t         GetStreamId(void) const        { return m_uiStreamId; }
	uint32_t         GetLostFrames(void) const      { return m_uiLostFrames; }	// voice frames lost on the way and filled in, of the stream so far
	char             GetModule(void) const          { return m_PSModule; }
	// a private call's (CPrivateCalls), GetModule() is its PrivateCode
	bool             IsPrivate(void) const          { return IsPrivateCode(m_PSModule); }
	CCallsign        GetUserCallsign(void) const    { std::lock_guard<std::mutex> lock(m_UserMutex); return m_DvHeader.GetMyCallsign(); }
	// the header's codec (a YSF header: p25 for VW), for the threads that do not open the stream
	ECodecType       GetCodecIn(void) const         { std::lock_guard<std::mutex> lock(m_UserMutex); return m_DvHeader.GetCodecIn(); }
	// the talker turned out to be someone else (a DMR ID learned from its talker
	// alias): what the dashboard shows, the modes got the header already
	void             SetUserCallsign(const CCallsign &cs) { std::lock_guard<std::mutex> lock(m_UserMutex); m_DvHeader.SetMyCallsign(cs); }
	char             GetRpt2Module(void) const      { return m_DvHeader.GetRpt2Module(); }
	CCodecStream    *GetCodecStream(void) const     { return m_CodecStream.get(); }
	// a D-Star frame's slow data, true with a new DPRS position
	bool             DprsIn(const CDvFramePacket &frame, double &lat, double &lon, std::string &aprs) { return m_Dprs.Add(frame.GetDstarPacketId(), frame.GetDvData(), lat, lon, aprs); }
	bool             DmrGpsIn(const CDvFramePacket &frame, double &lat, double &lon) { return m_DmrGps.Collect(frame.GetDmrPacketId(), frame.GetDvSync(), lat, lon); }
	bool             HasCodecStream(void) const      { return m_CodecStream != nullptr; }
	// whether the open stream goes through the transcoder, fixed when it opened
	bool             IsTranscoding(void) const      { return m_Transcode; }
	// whether the open stream's tcd codes D-Star or DMR for it (always for other codecs,
	// and for a stream not transcoded), fixed when it opened
	bool             TcdCodes(ECodecType codec) const { return !(m_TcdMissing & (ECodecType::dstar == codec ? TC_SETTINGS_NO_DSTAR : ECodecType::dmr == codec ? TC_SETTINGS_NO_DMR : 0)); }
	bool             IsCodecPipelineEmpty(void) { return !m_Transcode || !m_CodecStream || m_CodecStream->IsPipelineEmpty(); }	// a stream not transcoded waits for nothing there
	uint32_t         GetSourceTG(void) const        { return m_uiSourceTG; }
	void             SetSourceTG(uint32_t tg)       { m_uiSourceTG = tg; if (m_Transcode) m_CodecStream->UpdateSlowDataTG(tg); }

	// pass-through
	std::unique_ptr<CPacket> Pop()        { return m_Queue.Pop(); }
	std::unique_ptr<CPacket> PopWait()    { return m_Queue.PopWait(); }
	void Shutdown()                       { m_Queue.Shutdown(); }
	void StopCodecStream()                { if (m_CodecStream) m_CodecStream->Stop(); }
	bool IsEmpty()                        { return m_Queue.IsEmpty(); }

protected:
	// data
	CSafePacketQueue<std::unique_ptr<CPacket>> m_Queue;
	const char          m_PSModule;
	std::atomic<bool>   m_bOpen;
	std::atomic<uint16_t> m_uiStreamId;
	uint32_t            m_uiPacketCntr;
	CTimer              m_LastPacketTime;
	CTimer              m_OpenTime;		// since the stream opened
	unsigned            m_uiMaxTx = 0;	// [Modules] MaxTx of the module, 0 = no limit
	CDvHeaderPacket     m_DvHeader;
	mutable std::mutex  m_UserMutex;	// its MY may change while the stream runs
	std::shared_ptr<CClient> m_OwnerClient;
	std::unique_ptr<CCodecStream> m_CodecStream;
	std::atomic<bool> m_Transcode { false };	// this stream goes through the transcoder (decided when it opens)
	std::atomic<uint8_t> m_TcdMissing { 0 };	// TC_SETTINGS_NO_DSTAR, _NO_DMR of its tcd (decided when it opens)
	std::mutex        m_EndMutex;	// the two below: a late answer of the transcoder against PushEndPacket
	bool              m_bLastPushed { false };	// the last packet is in the output queue (not one the transcoder still has or lost)
	bool              m_bEndMade { false };		// and it is PushEndPacket's
	std::atomic<bool> m_bLastRouted { false };
	std::atomic<bool> m_bEcho { false };
	std::atomic<bool> m_bCut { false };
	std::atomic<uint32_t> m_uiSourceTG { 0 };	// set by the protocol after the stream opened, read by the others
	CDStarDprs          m_Dprs;
	CDmrGpsIn           m_DmrGps;

private:
	// lost frames: the position the next frame should have in its protocol's
	// frame cycle (-1: unknown) and how many frames this stream got filled in
	int                 m_iNextWireIdx { -1 };
	std::atomic<uint32_t> m_uiLostFrames { 0 };	// read by CloseStream for the report, written by the router
	// repeated AMBE+2 frames: the last one that came in, how often in a row, and
	// how many of this stream were muted
	uint8_t             m_LastAmbe2[9] {};
	int                 m_iAmbe2Repeats { 0 };
	uint32_t            m_uiMutedRepeats { 0 };

	void PushFrame(std::unique_ptr<CPacket> packet);
	void Enqueue(std::unique_ptr<CPacket> packet);	// into the output queue, under m_EndMutex
	bool FillLostFrames(const CPacket &next, double since);	// false: drop next, it came late or again
	void MuteRepeatedFrame(CPacket &frame);
};
