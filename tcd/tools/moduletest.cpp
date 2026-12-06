// moduletest -- checks the module slot table of ModuleIndex.h

#include <cstdio>
#include "ModuleIndex.h"

#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s\n", #c); return 1; } } while (0)

int main()
{
	CHECK(ModuleSlot('A') == 0);
	CHECK(ModuleSlot('Z') == 25);
	CHECK(ModuleSlot(' ') == kModuleOther);
	CHECK(ModuleSlot('a') == kModuleOther);

	SetModuleSlot(char(0x80), 0);
	SetModuleSlot(char(0xBF), 63);
	CHECK(ModuleSlot(char(0x80)) == 0);
	CHECK(ModuleSlot(char(0xBF)) == 63);
	CHECK(ModuleSlotOfKey((uint32_t(uint8_t(char(0xBF))) << 16) | 0x1234) == 63);

	std::printf("OK\n");
	return 0;
}
