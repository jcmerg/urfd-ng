// t_message_state -- how a private message ended, as its target says (MessageState.h)

#include <string>

#include "MessageState.h"
#include "check.h"

// nothing waits at a target that sends at once: delivered when the message is over
static void SentAtOnce()
{
	SMessageState s;
	CHECK(s.End() == EMessageEnd::delivered);
}

// no end while bursts of it wait at the target, then the one that is true
static void Waits()
{
	SMessageState s;
	s.waits = true;
	CHECK(s.End() == EMessageEnd::none);
	s.waits = false;
	CHECK(s.End() == EMessageEnd::delivered);
}

static void CutWhileItWaits()
{
	SMessageState s;
	s.waits = true;
	s.refused = "voice on its timeslot";
	CHECK(s.End() == EMessageEnd::dropped);
	CHECK(std::string(s.refused) == "voice on its timeslot");
	// the target has dropped its bursts, so none waits any more
	s.waits = false;
	CHECK(s.End() == EMessageEnd::dropped);
}

// one behind another has a state of its own
static void OneBehindAnother()
{
	SMessageState first, second;
	first.waits = second.waits = true;
	first.waits = false;
	CHECK(first.End() == EMessageEnd::delivered);
	CHECK(second.End() == EMessageEnd::none);
	second.refused = "the repeater is gone";
	CHECK(first.End() == EMessageEnd::delivered);
	CHECK(second.End() == EMessageEnd::dropped);
}

int main()
{
	SentAtOnce();
	Waits();
	CutWhileItWaits();
	OneBehindAnother();
	if (g_Failures)
		return 1;
	std::printf("t_message_state ok\n");
	return 0;
}
