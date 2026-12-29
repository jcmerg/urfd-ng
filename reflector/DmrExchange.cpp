// DmrExchange -- text messages between a DMR radio and one station of another protocol
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later
//
// The times and what a radio waits for were measured by RadioFoundry (docs/spec/dmr-data.md, 5.1
// and 5.1.1): a MOTOTRBO radio wants the response and, 1.5 s after it, the TMS acknowledgement as
// confirmed data; it repeats a text without them, as a new packet with the same or another number

#include <algorithm>

#include "DmrExchange.h"

// a hotspot puts its own into the slot type
static constexpr uint8_t kColourCode = 1;
// one: MMDVMHost makes the 15 a radio needs to wake up
static constexpr uint8_t kPreambles = 1;

static bool WantsResponse(const SDmrMessage &msg) { return msg.confirmed || msg.wantsAck; }

////////////////////////////////////////////////////////////////////////////////////////
// a text to the radio

bool CDmrExchange::Send(const SDmrFormat &format, const std::string &utf8, DmrClock::time_point now)
{
	const auto parts = SplitDmrText(utf8, kDmrTextUnits);
	m_Parts.assign(parts.begin(), parts.end());
	m_PartCount = m_Parts.size();
	m_PartIndex = 0;
	m_Format = format;
	m_End.reset();
	NextPart(now);
	return HasText();
}

void CDmrExchange::SendData(uint16_t port, const std::vector<uint8_t> &data, DmrClock::time_point now)
{
	m_Parts.assign(1, "");
	m_PartCount = m_PartIndex = 1;
	m_Format = EDmrTextFormat::standard;	// the response is all that is waited for
	m_End.reset();
	EncodeDmrDatagram(m_Station, m_Radio, port, m_Number, data, m_Part);
	Begin(now);
}

// the part in front, the exchange has no text without one
void CDmrExchange::NextPart(DmrClock::time_point now)
{
	m_Step = EStep::none;
	if (m_Parts.empty() || !EncodeDmrText(m_Format, m_Parts.front(), m_Station, m_Radio, m_Number, m_Part))
	{
		m_Parts.clear();
		return;
	}
	m_PartIndex++;
	Begin(now);
}

void CDmrExchange::Begin(DmrClock::time_point now)
{
	m_PartNumber = (EDmrTextFormat::motorola == m_Format) ? m_Number & 0x7F : m_Number;
	m_Number++;
	m_PartNs = 0;
	m_Tries = 0;
	m_Step = EStep::due;
	m_StepEnd = now;
}

void CDmrExchange::Check(DmrClock::time_point now)
{
	if (now < m_StepEnd)
		return;
	if (EStep::confirmed == m_Step)
		NextPart(now);		// that acknowledgement got lost
	else if (EStep::sent == m_Step)
	{
		if (m_Tries < kDmrTries)
			m_Step = EStep::due;
		else
			End(EDmrEnd::unconfirmed);
	}
}

// by the response or the text acknowledgement, one may be lost
void CDmrExchange::Confirmed(bool byText, DmrClock::time_point now)
{
	if (EStep::confirmed != m_Step)
	{
		m_Parts.pop_front();
		if (m_Parts.empty())
			m_End = EDmrEnd::confirmed;
	}
	if (byText || EDmrTextFormat::standard == m_Format)
		NextPart(now);
	else if (EStep::confirmed != m_Step)
	{
		// its text acknowledgement would run into the next part
		m_Step = EStep::confirmed;
		m_StepEnd = now + kDmrTextAckTime;
	}
}

void CDmrExchange::End(EDmrEnd end)
{
	m_End = end;
	m_Parts.clear();
	m_Step = EStep::none;
}

void CDmrExchange::Stop(void)
{
	m_Parts.clear();
	m_Step = EStep::none;
	m_End.reset();
	m_Bursts.clear();
	m_Response.clear();
	m_TextAck.reset();
}

std::optional<EDmrEnd> CDmrExchange::TextEnd(DmrClock::time_point now)
{
	Check(now);
	const auto end = m_End;
	m_End.reset();
	return end;
}

////////////////////////////////////////////////////////////////////////////////////////
// from the radio

EDmrGot CDmrExchange::Received(const CDmrDataAssembler &packet, DmrClock::time_point now)
{
	const auto &msg = packet.Get();
	m_Text = SDmrText();
	switch (packet.Error())
	{
	case EDmrDataError::none:
		break;
	case EDmrDataError::crc:
	case EDmrDataError::incomplete:
		if (WantsResponse(msg))
			m_Response = EncodeDmrResponse(msg, kDmrNackCrc, kColourCode, kPreambles);
		return EDmrGot::damaged;
	default:
		return EDmrGot::unknown;
	}

	if (msg.IsResponse())
	{
		m_TextAckEnd = {};
		// to a try of the text, the last one or an earlier one
		if (m_Tries && HasText() && (m_PartNs & (1 << (msg.response & 7))))
		{
			if (kDmrAck == (msg.response & kDmrResponseMask))
				Confirmed(false, now);
			else if (kDmrNackFinal == (msg.response & kDmrResponseMask) && EStep::confirmed != m_Step)
				End(EDmrEnd::refused);
		}
		return EDmrGot::nothing;
	}

	m_Received = msg;
	m_TextFormat = DecodeDmrText(msg, m_Text);
	if (m_Text.isAck)
	{
		if (WantsResponse(msg))
			m_Response = EncodeDmrResponse(msg, kDmrAck, kColourCode, kPreambles);
		if (m_Tries && HasText() && m_TextFormat == m_Format && m_Text.number == m_PartNumber)
			Confirmed(true, now);
		return EDmrGot::nothing;
	}
	if (EDmrTextFormat::unknown == m_TextFormat || m_Text.utf8.empty())
		return EDmrGot::unknown;

	while (!m_Delivered.empty() && now - m_Delivered.front().second >= kDmrRepeatTime)
		m_Delivered.pop_front();
	if (std::none_of(m_Delivered.begin(), m_Delivered.end(), [this](const auto &d) { return d.first == m_Text.utf8; }))
		return EDmrGot::text;
	Answer(now);
	return EDmrGot::repeat;
}

void CDmrExchange::Accept(DmrClock::time_point now)
{
	m_Delivered.emplace_back(m_Text.utf8, now);
	Answer(now);
}

void CDmrExchange::Acknowledge(void)
{
	if (WantsResponse(m_Received))
		m_Response = EncodeDmrResponse(m_Received, kDmrAck, kColourCode, kPreambles);
}

void CDmrExchange::Answer(DmrClock::time_point now)
{
	Acknowledge();
	m_TextAck.reset();
	if (m_Text.wantsAck)
	{
		m_TextAck.emplace();
		EncodeTextAck(m_TextFormat, m_Received, m_Text, m_Number++, *m_TextAck);
		m_Quiet = std::max(m_Quiet, now + kDmrAckGap);
	}
}

////////////////////////////////////////////////////////////////////////////////////////
// going out

void CDmrExchange::Load(const SDmrMessage &msg)
{
	const auto bursts = EncodeDmrMessage(msg, kColourCode, kPreambles);
	m_Bursts.assign(bursts.begin(), bursts.end());
}

bool CDmrExchange::NextBurst(DmrClock::time_point now, SDmrBurst &burst, bool &first)
{
	Check(now);
	if (now < m_NextBurst)
		return false;
	if (m_Bursts.empty())
	{
		m_First = true;
		m_IsPart = m_IsTextAck = false;
		if (!m_Response.empty())
		{
			m_Bursts.assign(m_Response.begin(), m_Response.end());
			m_Response.clear();
		}
		else if (now < m_Quiet)
			return false;
		else if (m_TextAck)
		{
			m_TextAck->ns = m_Ns++ & 7;
			Load(*m_TextAck);
			m_TextAck.reset();
			m_IsTextAck = true;
		}
		else if (EStep::due == m_Step)
		{
			// a try is a new packet with the same text number
			m_Part.ns = m_Ns++ & 7;
			m_PartNs |= 1 << m_Part.ns;
			Load(m_Part);
			m_Tries++;
			m_Step = EStep::sending;
			m_IsPart = true;
		}
	}
	if (m_Bursts.empty())
		return false;

	burst = m_Bursts.front();
	first = m_First;
	m_Bursts.pop_front();
	m_First = false;
	m_NextBurst = now + kDmrBurstTime;
	if (m_Bursts.empty())
	{
		const auto end = now + kDmrPreambleTime;
		if (m_IsTextAck)
			m_TextAckEnd = end + kDmrRetryTime;
		if (!m_IsPart)
			m_Quiet = end + kDmrAckGap;
		else if (EStep::sending == m_Step)
		{
			m_Step = EStep::sent;
			m_StepEnd = end + kDmrRetryTime;
		}
	}
	return true;
}
