# Unit tests of pure logic from reflector/ (no urfd globals, no network)
#   make check CXX=clang++

CXX = g++
CXXFLAGS = -O1 -W -Werror -std=c++17 -I../../reflector -I.

TESTS = t_station_table t_private_pool t_slot_owner t_dmr_relay

all : $(TESTS)

t_station_table : t_station_table.cpp ../../reflector/StationTable.cpp ../../reflector/StationTable.h ../../reflector/PrivateCode.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_station_table.cpp ../../reflector/StationTable.cpp

t_private_pool : t_private_pool.cpp ../../reflector/StationTable.cpp ../../reflector/StationTable.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_private_pool.cpp ../../reflector/StationTable.cpp

t_slot_owner : t_slot_owner.cpp ../../reflector/SlotOwner.h ../../reflector/PrivateCode.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_slot_owner.cpp

DMR_RELAY = $(addprefix ../../reflector/,DmrRelay.cpp BPTC19696.cpp CRC.cpp Golay2087.cpp Hamming.cpp Utils.cpp)
t_dmr_relay : t_dmr_relay.cpp $(DMR_RELAY) ../../reflector/DmrRelay.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_dmr_relay.cpp $(DMR_RELAY)

# the [Private] section needs reflector/inicheck, built beforehand
INICHECK = ../../reflector/inicheck

check : $(TESTS)
	@for t in $(TESTS); do ./$$t || exit 1; done
	@./inicheck_private.sh $(INICHECK)
	@echo all checks passed

clean :
	$(RM) $(TESTS)

.PHONY : all check clean
