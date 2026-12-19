#pragma once

// Position -- a station's position as a protocol read it from a stream
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later

#include <string>

#include "Callsign.h"

// where the position came from; a plugin's DMR GPS counts as dmr
enum class EPositionSource { dstar, dmr, ysf, m17 };

struct SPosition
{
	CCallsign       callsign;   // the talker
	char            module;     // 'A'..'Z', ' ' when the talker has no stream open
	EPositionSource source;
	double          lat, lon;   // exact, degrees
	std::string     aprs;       // D-Star GPS-A packet "CALL>DEST,PATH:info" without "$$CRCxxxx,", else empty
	bool            interlink = false;  // came over a reflector interlink (a peer's stream): the reflector it
	                                    // was heard on reports it to APRS-IS, not this one
};
