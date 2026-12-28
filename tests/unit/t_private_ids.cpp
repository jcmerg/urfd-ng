// t_private_ids -- PrivateIds of the links to DMR networks (PrivateIds.h)

#include "PrivateIds.h"
#include "check.h"

static int Match(const char *list, uint32_t id)
{
	CPrivateIds ids;
	ids.Set(list);
	return ids.Match(id);
}

static void Whole()
{
	CHECK(CPrivateIds::kWhole == Match("9990, 262993", 262993));
	CHECK(CPrivateIds::kWhole == Match("262*,262993", 262993));
	CHECK(0 == Match("262993", 2629931));
	CHECK(0 == Match("", 262993));
}

static void Patterns()
{
	CHECK(4 == Match("262*", 2621234));
	CHECK(4 == Match("262*", 262));
	CHECK(0 == Match("262*", 26));
	CHECK(4 == Match("262???", 262993));
	CHECK(0 == Match("262???", 2621234));
	CHECK(5 == Match("262*,2621*", 2621234));	// the closest one
	CHECK(3 == Match("2?2*", 2321234));
	CHECK(1 == Match("*", 1));
}

static void Invalid()
{
	std::vector<std::string> bad;
	const auto good = CPrivateIds::Parse("262993, 26*3, abc,,0123, 99999999, 123456789, 16777215, ^262, 262 *", bad);
	CHECK((good == std::vector<std::string>{ "262993", "16777215", "262*" }));
	CHECK((bad == std::vector<std::string>{ "26*3", "abc", "0123", "99999999", "123456789", "^262" }));
}

int main()
{
	Whole();
	Patterns();
	Invalid();
	return g_Failures ? 1 : 0;
}
