// t_private_pool -- which private stream a call takes (PickPrivateStream, StationTable.h)

#include <vector>
#include "StationTable.h"
#include "check.h"

using sec = std::chrono::seconds;

static const PrivateClock::time_point now = PrivateClock::time_point(std::chrono::hours(1000));

static SPoolEntry Free(bool transcoder, int closedAgo) { return { false, transcoder, now - sec(closedAgo) }; }
static SPoolEntry Open(bool transcoder) { return { true, transcoder, now - sec(100) }; }

static void TranscoderWins()
{
	// also when the one without was closed longer ago
	CHECK(1 == PickPrivateStream({ Free(false, 900), Free(true, 10) }, true, now));
	CHECK(0 == PickPrivateStream({ Free(true, 10), Free(false, 900) }, true, now));
	CHECK(1 == PickPrivateStream({ Free(false, 900), Free(true, 10) }, false, now));
}

static void WithoutTranscoder()
{
	// only between two of the same codec
	CHECK(1 == PickPrivateStream({ Open(true), Free(false, 10) }, true, now));
	CHECK(-1 == PickPrivateStream({ Open(true), Free(false, 10) }, false, now));
}

static void LongestClosed()
{
	CHECK(2 == PickPrivateStream({ Free(true, 10), Open(true), Free(true, 30), Free(true, 20) }, false, now));
	CHECK(1 == PickPrivateStream({ Free(false, 10), Free(false, 30) }, true, now));
	// one never used
	CHECK(1 == PickPrivateStream({ Free(true, 10), { false, true, {} } }, false, now));
}

static void NotJustClosed()
{
	CHECK(-1 == PickPrivateStream({ Free(true, 1) }, true, now));
	CHECK(0 == PickPrivateStream({ Free(true, 3) }, true, now));
	// the one with a transcoder just closed: the call goes without
	CHECK(1 == PickPrivateStream({ Free(true, 1), Free(false, 3) }, true, now));
}

static void None()
{
	CHECK(-1 == PickPrivateStream({}, true, now));
	CHECK(-1 == PickPrivateStream({ Open(true), Open(false) }, true, now));
}

int main()
{
	TranscoderWins();
	WithoutTranscoder();
	LongestClosed();
	NotJustClosed();
	None();
	return g_Failures ? 1 : 0;
}
