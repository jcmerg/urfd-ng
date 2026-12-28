// t_private_pool -- which private stream a call takes (PickPrivateStream, StationTable.h)

#include <vector>
#include "StationTable.h"
#include "check.h"

using sec = std::chrono::seconds;

static const PrivateClock::time_point now = PrivateClock::time_point(std::chrono::hours(1000));

static SPoolEntry Free(bool transcoder, bool kept = false, int closedAgo = 1000) { return { false, transcoder, kept, now - sec(closedAgo) }; }
static SPoolEntry Open(bool transcoder) { return { true, transcoder, false, now - sec(100) }; }

static void TranscoderWins()
{
	// also over the conversation's own channel and those nobody keeps
	CHECK(1 == PickPrivateStream({ Free(false), Free(true, true) }, true, -1));
	CHECK(1 == PickPrivateStream({ Free(false), Free(true, true) }, true, 0));
	CHECK(0 == PickPrivateStream({ Free(true, true), Free(false) }, true, -1));
	CHECK(1 == PickPrivateStream({ Free(false), Free(true) }, false, 0));
}

static void WithoutTranscoder()
{
	// only between two of the same codec
	CHECK(1 == PickPrivateStream({ Open(true), Free(false) }, true, -1));
	CHECK(-1 == PickPrivateStream({ Open(true), Free(false) }, false, 1));
}

static void OwnChannel()
{
	// also one closed just now
	CHECK(2 == PickPrivateStream({ Free(true), Free(true), Free(true, true, 0) }, true, 2));
	CHECK(1 == PickPrivateStream({ Free(true, true, 900), Free(true, true, 0) }, true, 1));
	// taken by another call: as a new conversation
	CHECK(1 == PickPrivateStream({ Open(true), Free(true) }, true, 0));
	CHECK(2 == PickPrivateStream({ Open(true), Free(true, true, 900), Free(true) }, true, 0));
	// no longer among the channels
	CHECK(0 == PickPrivateStream({ Free(true) }, true, 5));
}

static void NewConversation()
{
	// the first that no other keeps, whenever it was closed
	CHECK(0 == PickPrivateStream({ Free(true, false, 0), Free(true, false, 900) }, true, -1));
	CHECK(2 == PickPrivateStream({ Free(true, true, 900), Open(true), Free(true, false, 0), Free(true) }, false, -1));
	// all kept: none is refused, the one closed longest ago
	CHECK(2 == PickPrivateStream({ Free(true, true, 10), Open(true), Free(true, true, 30), Free(true, true, 20) }, false, -1));
	CHECK(0 == PickPrivateStream({ Free(true, true, 0) }, false, -1));
}

static void None()
{
	CHECK(-1 == PickPrivateStream({}, true, -1));
	CHECK(-1 == PickPrivateStream({ Open(true), Open(false) }, true, 0));
}

int main()
{
	TranscoderWins();
	WithoutTranscoder();
	OwnChannel();
	NewConversation();
	None();
	return g_Failures ? 1 : 0;
}
