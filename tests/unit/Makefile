# Unit tests of pure logic from reflector/ (no urfd globals, no network)
#   make check CXX=clang++

CXX = g++
CXXFLAGS = -O1 -W -Werror -std=c++17 -I../../reflector -I.

TESTS = t_station_table t_private_pool t_slot_owner t_message_state t_dmr_relay t_dmr_data t_dmr_text t_dmr_exchange t_conn_log t_private_ids t_access_rules

all : $(TESTS)

t_station_table : t_station_table.cpp ../../reflector/StationTable.cpp ../../reflector/StationTable.h ../../reflector/DmrText.h ../../reflector/PrivateCode.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_station_table.cpp ../../reflector/StationTable.cpp

t_private_pool : t_private_pool.cpp ../../reflector/StationTable.cpp ../../reflector/StationTable.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_private_pool.cpp ../../reflector/StationTable.cpp

t_slot_owner : t_slot_owner.cpp ../../reflector/SlotOwner.h ../../reflector/PrivateCode.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_slot_owner.cpp

t_message_state : t_message_state.cpp ../../reflector/MessageState.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_message_state.cpp

DMR_RELAY = $(addprefix ../../reflector/,DmrRelay.cpp BPTC19696.cpp CRC.cpp Golay2087.cpp Hamming.cpp Utils.cpp)
t_dmr_relay : t_dmr_relay.cpp $(DMR_RELAY) ../../reflector/DmrRelay.h ../../reflector/DmrBurst.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_dmr_relay.cpp $(DMR_RELAY)

DMR_DATA = $(addprefix ../../reflector/,DmrData.cpp BPTC19696.cpp CRC.cpp Golay2087.cpp Hamming.cpp Utils.cpp)
t_dmr_data : t_dmr_data.cpp $(DMR_DATA) ../../reflector/DmrData.h ../../reflector/DmrBurst.h dmr_bursts.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_dmr_data.cpp $(DMR_DATA)

t_dmr_text : t_dmr_text.cpp ../../reflector/DmrText.cpp $(DMR_DATA) ../../reflector/DmrText.h ../../reflector/DmrData.h dmr_bursts.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_dmr_text.cpp ../../reflector/DmrText.cpp $(DMR_DATA)

DMR_EXCHANGE = $(addprefix ../../reflector/,DmrExchange.cpp DmrText.cpp) $(DMR_DATA)
t_dmr_exchange : t_dmr_exchange.cpp $(DMR_EXCHANGE) $(addprefix ../../reflector/,DmrExchange.h DmrText.h DmrData.h) dmr_bursts.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_dmr_exchange.cpp $(DMR_EXCHANGE)

t_conn_log : t_conn_log.cpp ../../reflector/ConnLog.h ../../reflector/PrivateCode.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_conn_log.cpp

t_private_ids : t_private_ids.cpp ../../reflector/PrivateIds.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_private_ids.cpp

t_access_rules : t_access_rules.cpp ../../reflector/AccessRules.cpp ../../reflector/AccessRules.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_access_rules.cpp ../../reflector/AccessRules.cpp

# the [Private] and [Access] sections need reflector/inicheck, built beforehand
INICHECK = ../../reflector/inicheck

check : $(TESTS)
	@for t in $(TESTS); do ./$$t || exit 1; done
	@./inicheck_private.sh $(INICHECK)
	@./inicheck_access.sh $(INICHECK)
	@echo all checks passed

clean :
	$(RM) $(TESTS)

.PHONY : all check clean
