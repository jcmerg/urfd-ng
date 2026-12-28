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
#include "PrivateCode.h"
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

	// private channels (PrivateChannels): codes and slots behind the modules
	const std::string one = "ServerAddress = 127.0.0.1\nPort = 10100\nModules = FS\n";
	{
		// without the key: 8 with one reflector
		CConfigure conf;
		CHECK(!readIni(conf, one, err));
		const std::string all(conf.GetAllMods());
		CHECK(all.size() == 10 && all.substr(0, 2) == "FS" && all == g_Modules.AllCodes());
		CHECK(conf.GetTCMods() == "FS");
		CHECK(g_Modules.Label(all[2]) == "P1" && ModuleSlot(all[2]) == 26);
		CHECK(g_Modules.Label(all[9]) == "P8" && ModuleSlot(all[9]) == 33);
		CHECK(g_Modules.LetterOf(all[2]) == PrivateCode(0) && g_Modules.Code(0, PrivateCode(0)) == all[2]);
		CHECK(g_Modules.IsPrivate(all[2]) && !g_Modules.IsPrivate('F') && !g_Modules.IsPrivate(' ') && !g_Modules.IsPrivate(PrivateCode(8)));
		CHECK(g_Modules.CodeOfSlot(26) == all[2] && g_Modules.CodeOfSlot(5) == 'F' && g_Modules.CodeOfSlot(34) == ' ');
		CHECK(g_Modules.Labels(all.substr(0, 4), ' ') == "F S P1 P2" && g_Modules.Labels("FS", ' ') == "FS");
		CHECK(!g_Modules.Reflector(0).privStandby);
		CHECK(!conf.GetPrivateDevices());
	}
	{
		CConfigure conf;
		CHECK(!readIni(conf, one + "PrivateChannels = 0\nPrivateDevices = on\n", err));
		CHECK(conf.GetAllMods() == "FS" && ModuleSlot(PrivateCode(0)) == kModuleOther);
		CHECK(conf.GetPrivateDevices());
	}
	{
		// 26 modules and 26 private channels
		CConfigure conf;
		CHECK(!readIni(conf, "ServerAddress = 127.0.0.1\nPort = 10100\nModules = ABCDEFGHIJKLMNOPQRSTUVWXYZ\nPrivateChannels = 26\n", err));
		CHECK(conf.GetAllMods().size() == 52 && ModuleSlot(conf.GetAllMods().back()) == 51);
	}
	const std::string two = "Reflector = main 127.0.0.1 10100 - AS\nReflector = club ref.example.org 10100 - AS\n";
	{
		// several: none without the key
		CConfigure conf;
		CHECK(!readIni(conf, two, err));
		CHECK(conf.GetAllMods() == std::string("\x80\x81\x82\x83"));
		CHECK(ModuleSlot(char(0x83)) == 3 && ModuleSlot(char(0x84)) == kModuleOther);
	}
	{
		// all modules first, then the private channels in line order
		CConfigure conf;
		CHECK(!readIni(conf, two + "PrivateChannels = main/8 club/4\nStandbyModules = club/F\n", err));
		const std::string all(conf.GetAllMods());
		CHECK(all.size() == 17 && all == g_Modules.AllCodes());
		bool used[kModuleSlots] = {};
		for (size_t i = 0; i < all.size(); i++)
		{
			const int slot = ModuleSlot(all[i]);
			CHECK(slot != kModuleOther && !used[slot]);
			used[slot] = true;
			CHECK(g_Modules.IsPrivate(all[i]) == (i >= 5));
			CHECK(g_Modules.CodeOfSlot(slot) == all[i]);
		}
		CHECK(g_Modules.Label(all[5]) == "main/P1" && g_Modules.Label(all[13]) == "club/P1");
		const char p4 = g_Modules.Code(1, PrivateCode(3));
		CHECK(p4 != 0 && g_Modules.Label(p4) == "club/P4" && g_Modules.LetterOf(p4) == PrivateCode(3) && g_Modules.ReflectorOf(p4) == 1);
		CHECK(g_Modules.Code(1, PrivateCode(4)) == 0);
		CHECK(g_Modules.Codes(1).size() == 7 && g_Modules.Codes(1).back() == p4);	// modules, standby, private
		// PrivateStandby = auto: each reflector by its own standby modules
		CHECK(!g_Modules.Reflector(0).privStandby && g_Modules.Reflector(1).privStandby);
	}
	for (const auto &[line, standby] : { std::make_pair("", true), std::make_pair("PrivateStandby = off\n", false) })
	{
		CConfigure conf;
		CHECK(!readIni(conf, "ServerAddress = 127.0.0.1\nPort = 10100\nModules = F\nStandbyModules = S\n" + std::string(line), err));
		CHECK(g_Modules.Reflector(0).privStandby == standby);
	}
	{
		CConfigure conf;
		CHECK(!readIni(conf, one + "PrivateStandby = on\n", err));
		CHECK(g_Modules.Reflector(0).privStandby);
	}
	{	// the fixed words in any case
		CConfigure conf;
		CHECK(!readIni(conf, one + "PrivateStandby = On\nPrivateDevices = ON\nDeviceChannels = Pool\nTranscode = Audio\nDeviceSerial = None\nCodecDStar = DVSI\n", err));
		CHECK(g_Modules.Reflector(0).privStandby && conf.GetPrivateDevices() && conf.GetDeviceChannels() == 1 && !conf.GetTranscodeDirect() && conf.GetNoDevices());
		CHECK(conf.GetCodecChoice(kChoiceDStar) == "dvsi");
	}
	CHECK(refused("Reflector = r1 127.0.0.1 10100 - ABCDEFGHIJKLMNOPQRSTUVWXYZ\n"
	              "Reflector = r2 127.0.0.1 10101 - ABCDEFGHIJKLMNOPQRSTUVWXYZ\n"
	              "Reflector = r3 127.0.0.1 10102 - ABCDEFGH\nPrivateChannels = r1/8\n", "PrivateChannels: at most 64"));
	CHECK(refused(one + "PrivateChannels = 27\n", "PrivateChannels"));
	CHECK(refused(one + "PrivateChannels = -1\n", "PrivateChannels"));
	CHECK(refused(two + "PrivateChannels = x/4\n", "PrivateChannels"));
	CHECK(refused(two + "PrivateChannels = 8\n", "PrivateChannels"));
	CHECK(refused(one + "StandbyModules = P1\n", "StandbyModules"));
	CHECK(refused(one + "DeviceModules = S P1\n", "DeviceModules"));
	CHECK(refused(one + "DeviceModules = S p1\n", "DeviceModules"));
	CHECK(refused(two + "PrivateChannels = club/4\nDeviceModules = club/P1\n", "DeviceModules"));

	// refusals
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
