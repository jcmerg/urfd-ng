#pragma once

// SlotOwner -- whose call has a slot of a client: a timeslot of a DMR hotspot, or an M17
// client as a whole. Under the clients lock, as the client it belongs to
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <cstdint>

#include "PacketStream.h"
#include "PrivateCode.h"
#include "Timer.h"

// a slot stays with its last call this long (seconds) before another one may take it
#define MMDVM_SLOT_HANGTIME         5
// a text message has no end of its own, and the radio it goes to answers at once: it has
// ended when two of its bursts (60 ms each) are overdue
#define MMDVM_DATA_GAP              0.12

struct SSlotOwner
{
	char mod = ' ';			// the module, the PrivateCode of a private call or kPrivateData
	CTimer time;			// since the call's last packet
	uint64_t pair = 0;		// the two stations of a private call (SPrivateRoute::pair), else 0
	bool talking = false;	// a private call: the client itself talks

	// a packet of the call on mod; another call than before ends the private one
	void Set(char m)
	{
		if (mod != m)
		{
			pair = 0;
			talking = false;
		}
		mod = m;
		time.start();
	}

	// another call than this private one or message has it, or its hang time
	bool IsOfAnother(char code, uint64_t stations) const
	{
		return mod != ' ' && time.time() < MMDVM_SLOT_HANGTIME && (mod != code || pair != stations);
	}

	// a message between these two has it, whoever of them sends
	bool HasMessage(uint64_t stations) const
	{
		return kPrivateData == mod && pair == stations && time.time() < MMDVM_SLOT_HANGTIME;
	}

	// CProtocol::TakePrivateSlot
	bool TakePrivate(char code, uint64_t stations, bool own)
	{
		const double quiet = time.time();
		if (!own && mod != ' ' && quiet < MMDVM_SLOT_HANGTIME)
		{
			// another call has it, or its hang time. The answer of the client's own partner
			// does not wait for that, only until the client has ended (or its end got lost)
			if (pair != stations || (talking && quiet < (kPrivateData == mod ? MMDVM_DATA_GAP : STREAM_TIMEOUT)))
				return false;
			// a call does not go into a message under way, not even between the same two
			if (kPrivateData == mod && kPrivateData != code && quiet < MMDVM_DATA_GAP)
				return false;
		}
		Set(code);
		pair = stations;
		talking = own;
		return true;
	}
};
