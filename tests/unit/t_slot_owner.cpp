// t_slot_owner -- whose call has a slot (SlotOwner.h): the busy rule of private calls

#include <chrono>
#include <cstdio>
#include <thread>
#include "SlotOwner.h"
#include "check.h"

static const uint64_t PAIR = 11, OTHER = 22;

static void FreeSlotIsTaken()
{
	SSlotOwner s;
	CHECK(s.TakePrivate('1', PAIR, false));
	CHECK(s.mod == '1' && s.pair == PAIR && !s.talking);
}

static void ModuleHoldsTheSlot()
{
	SSlotOwner s;
	s.Set('A');
	CHECK(!s.TakePrivate('1', PAIR, false));
	CHECK(s.mod == 'A');
	// the client's own key-up wins
	CHECK(s.TakePrivate('1', PAIR, true));
	CHECK(s.mod == '1' && s.talking);
}

static void OtherPairWaitsForTheHangTime()
{
	SSlotOwner s;
	CHECK(s.TakePrivate('1', PAIR, false));
	CHECK(!s.TakePrivate('2', OTHER, false));
	CHECK(s.mod == '1' && s.pair == PAIR);
}

static void PartnerAnswersAtOnce()
{
	SSlotOwner s;
	CHECK(s.TakePrivate('1', PAIR, false));
	CHECK(s.TakePrivate('2', PAIR, false));
	CHECK(s.mod == '2' && s.pair == PAIR);
}

static void PartnerWaitsWhileTheClientTalks()
{
	SSlotOwner s;
	CHECK(s.TakePrivate('1', PAIR, true));
	CHECK(!s.TakePrivate('2', PAIR, false));
	// the client has ended
	s.talking = false;
	CHECK(s.TakePrivate('2', PAIR, false));
	CHECK(s.mod == '2' && !s.talking);
}

static void AnotherCallEndsThePrivateOne()
{
	SSlotOwner s;
	CHECK(s.TakePrivate('1', PAIR, true));
	s.Set('A');
	CHECK(s.mod == 'A' && s.pair == 0 && !s.talking);
}

static void OwnCallsKeepThePair()
{
	SSlotOwner s;
	CHECK(s.TakePrivate('1', PAIR, true));
	s.Set('1');		// its next packet
	CHECK(s.pair == PAIR && s.talking);
}

// text messages: all have the same code, the pair tells them apart, and none has an end of its own
static void Messages()
{
	SSlotOwner s;
	CHECK(!IsPrivateCode(kPrivateData));
	CHECK(s.TakePrivate(kPrivateData, PAIR, false));
	CHECK(s.TakePrivate(kPrivateData, PAIR, false));	// its next burst
	CHECK(!s.TakePrivate(kPrivateData, OTHER, false));
	CHECK(s.pair == PAIR);
	// the client answers: nothing goes out to it meanwhile, from the partner neither
	CHECK(s.TakePrivate(kPrivateData, PAIR, true));
	CHECK(!s.TakePrivate(kPrivateData, PAIR, false));
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	CHECK(!s.TakePrivate(kPrivateData, OTHER, false));
	CHECK(!s.IsOfAnother(kPrivateData, PAIR) && s.IsOfAnother(kPrivateData, OTHER) && s.IsOfAnother('A', PAIR));
	CHECK(!SSlotOwner().IsOfAnother(kPrivateData, PAIR));
	CHECK(s.TakePrivate(kPrivateData, PAIR, false));
}

// a call between the same two does not go into a message, the client's own key-up does
static void NoCallIntoAMessage()
{
	SSlotOwner s;
	CHECK(s.TakePrivate(kPrivateData, PAIR, false));
	CHECK(!s.TakePrivate('1', PAIR, false));
	CHECK(s.mod == kPrivateData && s.pair == PAIR);
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	CHECK(s.TakePrivate('1', PAIR, false));
	CHECK(s.TakePrivate(kPrivateData, PAIR, false));
	CHECK(s.TakePrivate('1', PAIR, true));
}

// a message between the two is there, whoever sends: another text can wait behind it
static void MessageOfThePair()
{
	SSlotOwner s;
	CHECK(!s.HasMessage(PAIR));
	CHECK(s.TakePrivate(kPrivateData, PAIR, true));
	CHECK(s.HasMessage(PAIR) && !s.HasMessage(OTHER));
	CHECK(s.TakePrivate('1', PAIR, true));
	CHECK(!s.HasMessage(PAIR));
}

int main()
{
	NoCallIntoAMessage();
	MessageOfThePair();
	Messages();
	FreeSlotIsTaken();
	ModuleHoldsTheSlot();
	OtherPairWaitsForTheHangTime();
	PartnerAnswersAtOnce();
	PartnerWaitsWhileTheClientTalks();
	AnotherCallEndsThePrivateOne();
	OwnCallsKeepThePair();
	if (g_Failures)
		return 1;
	std::printf("t_slot_owner ok\n");
	return 0;
}
