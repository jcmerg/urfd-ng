#pragma once

// ConnLog -- one log line for what happens to several transcoder connections at once
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <chrono>
#include <iostream>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "PrivateCode.h"

// Every module and private channel has a connection of its own; at a start all of them
// open within a moment. Note() keeps what happened to one, Flush() (called every
// 100 ms or so) writes a line per text with all its modules, a second after the first
class CConnLog
{
public:
	using Clock = std::chrono::steady_clock;

	void Note(const std::string &text, char module, Clock::time_point now = Clock::now())
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		for (const auto &e : m_Entries)
			if (e.text == text && e.modules.count(uint8_t(module)))
			{
				write();	// the same again: what came in between stays in between
				break;
			}
		if (m_Entries.empty())
			m_First = now;
		for (auto &e : m_Entries)
			if (e.text == text)
			{
				e.modules.insert(uint8_t(module));
				return;
			}
		m_Entries.push_back({ text, { uint8_t(module) } });
	}

	// all: also what is not a second old yet
	void Flush(bool all = false, Clock::time_point now = Clock::now())
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		if (all || now - m_First >= std::chrono::seconds(1))
			write();
	}

	// "module A", "modules ABS, private channels P1-P8"
	static std::string Names(const std::set<uint8_t> &modules)
	{
		std::string letters, channels;
		int count = 0;
		for (auto it = modules.begin(); it != modules.end(); ++it)
		{
			if (!IsPrivateCode(char(*it)))
			{
				letters += char(*it);
				continue;
			}
			const auto first = *it;
			auto last = first;
			for (auto next = std::next(it); next != modules.end() && *next == last + 1; ++next)
				last = *(it = next);
			count += last - first + 1;
			channels += (channels.empty() ? "" : " ") + PrivateLabel(char(first));
			if (last != first)
				channels += "-" + PrivateLabel(char(last));
		}
		std::string names;
		if (!letters.empty())
			names = (letters.size() > 1 ? "modules " : "module ") + letters;
		if (count)
			names += (names.empty() ? "" : ", ") + std::string(count > 1 ? "private channels " : "private channel ") + channels;
		return names;
	}

private:
	struct SEntry { std::string text; std::set<uint8_t> modules; };

	void write()
	{
		for (const auto &e : m_Entries)
		{
			std::ostringstream s;	// in one piece: other threads log too
			s << e.text << ": " << Names(e.modules) << "\n";
			std::cout << s.str() << std::flush;	// all on one stream, which keeps their order
		}
		m_Entries.clear();
	}

	std::mutex m_Mutex;
	std::vector<SEntry> m_Entries;
	Clock::time_point m_First;
};
