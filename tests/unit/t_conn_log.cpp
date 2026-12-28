// t_conn_log -- the joined log lines of the transcoder connections (ConnLog.h)

#include "ConnLog.h"
#include "check.h"

static const CConnLog::Clock::time_point t0 = CConnLog::Clock::time_point(std::chrono::hours(1000));
using ms = std::chrono::milliseconds;

int main()
{
	const uint8_t p1 = uint8_t(PrivateCode(0));
	CHECK(CConnLog::Names({ 'A' }) == "module A");
	CHECK(CConnLog::Names({ 'S', 'A', 'F' }) == "modules AFS");
	CHECK(CConnLog::Names({ p1 }) == "private channel P1");
	CHECK(CConnLog::Names({ 'A', 'B', p1, uint8_t(p1 + 1), uint8_t(p1 + 2) }) == "modules AB, private channels P1-P3");
	CHECK(CConnLog::Names({ p1, uint8_t(p1 + 2), uint8_t(p1 + 3) }) == "private channels P1 P3-P4");

	std::ostringstream out;
	auto *was = std::cout.rdbuf(out.rdbuf());
	CConnLog log;
	log.Note("open", 'A', t0);
	log.Note("open", 'B', t0 + ms(900));
	log.Flush(false, t0 + ms(999));
	const bool early = !out.str().empty();
	log.Flush(false, t0 + ms(1000));
	const std::string joined = out.str();
	// open, closed and open again within the second: all three are there, in order
	out.str("");
	log.Note("open", 'A', t0 + ms(5000));
	log.Note("closed", 'A', t0 + ms(5100));
	log.Note("open", 'A', t0 + ms(5200));
	log.Flush(true, t0 + ms(5300));
	log.Flush(true, t0 + ms(5300));
	std::cout.rdbuf(was);
	CHECK(!early);
	CHECK(joined == "open: modules AB\n");
	CHECK(out.str() == "open: module A\nclosed: module A\nopen: module A\n");
	return g_Failures;
}
