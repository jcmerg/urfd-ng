// CServicePacer: a program's audio by the clock
#include "check.h"
#include "ServicePacer.h"

using E = CServicePacer::ENext;
using A = CServicePacer::EAdd;
using std::chrono::milliseconds;

static const CServicePacer::Clock::time_point t0 = CServicePacer::Clock::now();
static CServicePacer::Frame Tone(int16_t v) { CServicePacer::Frame f; f.fill(v); return f; }

// what goes out at this time: -1 for nothing, -2 for the end, else the frame's first sample
static int At(CServicePacer &p, int ms)
{
	CServicePacer::Frame f;
	switch (p.Next(t0 + milliseconds(ms), f))
	{
	case E::nothing: return -1;
	case E::over:    return -2;
	case E::frame:   break;
	}
	return f[0] == f[159] ? f[0] : -3;
}

static void Early()
{
	CServicePacer p;
	p.Start(t0);
	for (int i = 1; i <= 100; i++)
		CHECK(A::taken == p.Add(Tone(int16_t(i))));
	CHECK(A::full == p.Add(Tone(101)));
	CHECK(A::stillfull == p.Add(Tone(102)));
	for (int i = 0; i < 100; i++)
	{
		CHECK(p.Due() <= t0 + milliseconds(20 * i));
		CHECK(At(p, 20 * i) == i + 1);
		CHECK(At(p, 20 * i + 19) == -1);
		if (i == 0)
			CHECK(A::taken == p.Add(Tone(0)) && A::stillfull == p.Add(Tone(0)));
	}
	// the end comes after what waits, and the program may go on before it
	p.End();
	CHECK(p.IsEnding() && At(p, 2000) == 0);
	p.GoOn();
	CHECK(At(p, 2020) == -1);
	p.End();
	CHECK(At(p, 2021) == -2);
}

static void Late()
{
	CServicePacer p;
	p.Start(t0);
	p.Add(Tone(1));
	CHECK(At(p, 0) == 1);
	// 70 ms late: nothing meanwhile, then the clock begins with it
	CHECK(At(p, 20) == -1);
	CHECK(p.Due() == t0 + milliseconds(200));
	p.Add(Tone(2));
	p.Add(Tone(3));
	CHECK(At(p, 90) == 2 && At(p, 100) == -1 && At(p, 110) == 3);
	// silence after 200 ms without audio, one frame each 20 ms, until there is some again
	CHECK(At(p, 130) == -1 && At(p, 309) == -1);
	CHECK(At(p, 310) == 0 && At(p, 311) == -1 && At(p, 330) == 0);
	p.Add(Tone(4));
	CHECK(At(p, 340) == -1 && At(p, 350) == 4);
	// over after 2 s
	CHECK(At(p, 370) == -1);
	int silent = 0, over = 0;
	for (int ms = 371; ms < 2500 && !over; ms++)
	{
		const int v = At(p, ms);
		silent += v == 0;
		if (v == -2)
			over = ms;
	}
	CHECK(over == 2350 && silent == 90);
}

static void HeldUp()
{
	// this thread was held up for a second: no second of audio at once
	CServicePacer p;
	p.Start(t0);
	for (int i = 0; i < 60; i++)
		p.Add(Tone(5));
	CHECK(At(p, 0) == 5);
	CHECK(At(p, 1000) == 5 && At(p, 1000) == -1 && At(p, 1020) == 5);
	// nothing ever came
	p.Start(t0);
	CHECK(At(p, 0) == -1 && At(p, 199) == -1 && At(p, 200) == 0 && At(p, 2000) == -2);
}

int main()
{
	Early();
	Late();
	HeldUp();
	return g_Failures;
}
