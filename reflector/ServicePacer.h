#pragma once

// ServicePacer -- the audio of a program on its way to a station: it comes in 20 ms pieces, early,
// late or not at all, and goes out by a clock of 20 ms
//
// What comes early waits, up to kMaxEarly. Without audio nothing goes out for kGap, then silence,
// and after kGiveUp the talk is over. Pure logic: no lock, no globals, the time is passed in.
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>

class CServicePacer
{
public:
	using Clock = std::chrono::steady_clock;
	using Frame = std::array<int16_t, 160>;
	static constexpr std::chrono::milliseconds kFrame { 20 }, kGap { 200 }, kGiveUp { 2000 };
	static constexpr size_t kMaxEarly = 100;	// 2 s

	// a talk begins
	void Start(Clock::time_point now)
	{
		m_Queue.clear();
		m_Ending = m_Silent = m_Full = false;
		m_Waiting = true;
		m_Next = m_Last = now;
	}
	enum class EAdd { taken, full, stillfull };	// full: the first one of this talk that was too early
	EAdd Add(const Frame &pcm)
	{
		if (m_Queue.size() < kMaxEarly)
		{
			m_Queue.push_back(pcm);
			return EAdd::taken;
		}
		const bool first = !m_Full;
		m_Full = true;
		return first ? EAdd::full : EAdd::stillfull;
	}
	// the program has said all of it: what waits still goes out. It may go on before that is over
	void End(void)       { m_Ending = true; }
	void GoOn(void)      { m_Ending = false; }
	bool IsEnding(void) const { return m_Ending; }

	// What is to be done now, asked again until it is nothing
	enum class ENext { nothing, frame, over };
	ENext Next(Clock::time_point now, Frame &pcm)
	{
		if (now < m_Next)
			return ENext::nothing;
		if (!m_Queue.empty())
		{
			// after a pause the clock begins with this one, also when this thread was held up
			if (m_Waiting || now - m_Next > kGap)
				m_Next = now;
			m_Waiting = m_Silent = false;
			pcm = m_Queue.front();
			m_Queue.pop_front();
			m_Last = now;
			m_Next += kFrame;
			return ENext::frame;
		}
		if (m_Ending || now - m_Last >= kGiveUp)
			return ENext::over;
		if (!m_Silent && now - m_Last < kGap)
		{
			m_Waiting = true;
			return ENext::nothing;
		}
		m_Next = m_Silent ? std::max(m_Next, now - kGap) + kFrame : now + kFrame;
		m_Silent = true;
		m_Waiting = false;
		pcm.fill(0);
		return ENext::frame;
	}
	// when to ask again, if nothing comes before
	Clock::time_point Due(void) const
	{
		return m_Waiting && m_Queue.empty() && !m_Ending ? m_Last + kGap : m_Next;
	}

private:
	std::deque<Frame> m_Queue;
	bool m_Ending = false;
	bool m_Waiting = false;	// nothing was there when it was due
	bool m_Silent = false;	// silence goes out
	bool m_Full = false;
	Clock::time_point m_Next, m_Last;	// the next frame, the last one of the program's
};
