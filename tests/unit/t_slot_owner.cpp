// t_slot_owner -- whose call has a slot (SlotOwner.h): the busy rule of private calls

#include <cstdio>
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

int main()
{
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
