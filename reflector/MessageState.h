#pragma once

// MessageState -- what the called station's protocol tells the caller's about a private message
// that goes there (SPrivateData). The caller's writes the log line, once the message has an end
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <atomic>

enum class EMessageEnd { none, delivered, dropped };

struct SMessageState
{
	// why the called side wants no more of the message, nullptr while it goes on: that side sets it
	// (a string literal), the caller's stops
	std::atomic<const char *> refused { nullptr };
	// bursts of it wait at the called side to be sent, it may still cut them
	std::atomic<bool> waits { false };

	// how it ended, asked when the caller has sent all of it
	EMessageEnd End(void) const
	{
		// in this order: a message that is cut has refused before it waits no more
		const bool open = waits;
		return refused ? EMessageEnd::dropped : open ? EMessageEnd::none : EMessageEnd::delivered;
	}
};
