// moduletest -- checks the module slot table of ModuleIndex.h and the module map
// of the Reflector lines (ModuleMap.h, Configure.cpp)

#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <unistd.h>
#include "ModuleIndex.h"
#include "ModuleMap.h"
#include "Configure.h"

#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)

// reads text as tcd.ini into conf; returns ReadData's result (true on failure),
// what it wrote to stderr in err
static bool readIni(CConfigure &conf, const std::string &text, std::string &err)
{
	char path[] = "/tmp/moduletest-XXXXXX";
	const int fd = mkstemp(path);
	if (fd < 0)
		return true;
	close(fd);
	{
		std::ofstream f(path);
		f << text;
	}
	std::ostringstream captured, quiet;
	auto *olderr = std::cerr.rdbuf(captured.rdbuf());
	auto *oldout = std::cout.rdbuf(quiet.rdbuf());
	const bool failed = conf.ReadData(path);
	std::cerr.rdbuf(olderr);
	std::cout.rdbuf(oldout);
	unlink(path);
	err = captured.str();
	return failed;
}

// the ini is refused with a message that contains what
static bool refused(const std::string &text, const std::string &what)
{
	CConfigure conf;
	std::string err;
	if (!readIni(conf, text, err))
	{
		std::printf("not refused:\n%s\n", text.c_str());
		return false;
	}
	if (std::string::npos == err.find(what))
	{
		std::printf("message without '%s': %s\n", what.c_str(), err.c_str());
		return false;
	}
	return true;
}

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

	std::string err;
	{
		// today's keys: one reflector, letters as codes
		CConfigure conf;
		CHECK(!readIni(conf, "ServerAddress = 127.0.0.1\nPort = 10100\nPassword = abc\nModules = AS\nDeviceModules = SA\n", err));
		CHECK(!g_Modules.Multi());
		CHECK(g_Modules.Reflectors() == 1);
		CHECK(conf.GetTCMods() == "AS");
		CHECK(g_Modules.Label('A') == "A");
		CHECK(conf.GetDeviceMods() == "SA");
		CHECK(conf.GetAddress() == "127.0.0.1" && conf.GetPort() == 10100 && conf.GetPassword() == "abc");
		std::string codes;
		CHECK(g_Modules.ParseLabels("SA", codes) && codes == "SA");
		CHECK(g_Modules.Labels("SA", ' ') == "SA");
	}
	{
		// one Reflector line: as today's keys
		CConfigure conf;
		CHECK(!readIni(conf, "Reflector = main 127.0.0.1 10100 - AS\nDeviceModules = SA\nStandbyModules = F\n", err));
		CHECK(!g_Modules.Multi());
		CHECK(g_Modules.Label('A') == "A");
		CHECK(g_Modules.Code(0, 'A') == 'A');
		CHECK(conf.GetTCMods() == "ASF");
		CHECK(conf.GetStandbyMods() == "F");
		CHECK(conf.GetDeviceMods() == "SA");
		CHECK(conf.GetAddress() == "127.0.0.1" && conf.GetPort() == 10100 && conf.GetPassword().empty());
	}
	{
		// two Reflector lines: qualified references, codes from 0x80
		CConfigure conf;
		CHECK(!readIni(conf,
			"Reflector = main 127.0.0.1 10100 - AS\n"
			"Reflector = club ref.example.org 10101 s3cret AS\n"
			"DeviceModules = main/S club/A\n"
			"StandbyModules = club/F\n", err));
		CHECK(g_Modules.Multi());
		CHECK(g_Modules.Reflectors() == 2);
		CHECK(g_Modules.Reflector(1).name == "club" && g_Modules.Reflector(1).password == "s3cret" && g_Modules.Reflector(1).port == 10101);
		CHECK(g_Modules.Label(g_Modules.Code(1, 'A')) == "club/A");
		CHECK(g_Modules.Code(0, 'A') != g_Modules.Code(1, 'A'));
		CHECK(g_Modules.Code(0, 'F') == 0);
		const char ca = g_Modules.Code(1, 'A');
		CHECK(g_Modules.ReflectorOf(ca) == 1 && g_Modules.LetterOf(ca) == 'A');
		CHECK(uint8_t(g_Modules.Code(0, 'A')) == 0x80);
		CHECK(ModuleSlot(g_Modules.Code(1, 'F')) == 4);
		CHECK(g_Modules.AllCodes().size() == 5);
		CHECK(g_Modules.Codes(1) == std::string({ g_Modules.Code(1, 'A'), g_Modules.Code(1, 'S'), g_Modules.Code(1, 'F') }));
		CHECK(conf.GetStandbyMods() == std::string(1, g_Modules.Code(1, 'F')));
		CHECK(conf.GetTCMods().size() == 5 && conf.GetTCMods().back() == g_Modules.Code(1, 'F'));
		CHECK(conf.GetDeviceMods() == std::string({ g_Modules.Code(0, 'S'), g_Modules.Code(1, 'A') }));
		CHECK(g_Modules.Labels(conf.GetDeviceMods(), ' ') == "main/S club/A");
		std::string codes;
		CHECK(g_Modules.ParseLabels("club/A main/S", codes) && codes == std::string({ g_Modules.Code(1, 'A'), g_Modules.Code(0, 'S') }));
		CHECK(!g_Modules.ParseLabels("club/A club/A", codes));
		CHECK(!g_Modules.ParseLabels("club/X", codes));
		CHECK(!g_Modules.ParseLabels("A", codes));
		CHECK(g_Modules.Label(' ').empty() && g_Modules.Label(0).empty());
	}

	// refusals
	const std::string two = "Reflector = main 127.0.0.1 10100 - AS\nReflector = club ref.example.org 10100 - AS\n";
	CHECK(refused("ServerAddress = 127.0.0.1\nReflector = main 127.0.0.1 10100 - AS\n", "Reflector"));
	CHECK(refused("Reflector = club 127.0.0.1 10100 - AS\nReflector = club ref.example.org 10100 - B\n", "club"));
	CHECK(refused("Reflector = toolongname 127.0.0.1 10100 - AS\n", "name"));
	CHECK(refused(two + "DeviceModules = A\n", "DeviceModules"));
	CHECK(refused(two + "DeviceModules = club/X\n", "club/X"));
	CHECK(refused(two + "StandbyModules = club/A\n", "StandbyModules"));
	CHECK(refused("Reflector = main 127.0.0.1 10100 - ABCDEFGHIJKLMNOPQRSTUVWXYZA\n", "26"));
	CHECK(refused("Reflector = r1 127.0.0.1 10100 - ABCDEFGHIJKLMNOPQRSTUVWXYZ\n"
	              "Reflector = r2 127.0.0.1 10101 - ABCDEFGHIJKLMNOPQRSTUVWXYZ\n"
	              "Reflector = r3 127.0.0.1 10102 - ABCDEFGHIJKLM\n", "64"));

	std::printf("OK\n");
	return 0;
}
