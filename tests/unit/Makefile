# Unit tests of logic from reflector/ (no network; no urfd globals but in t_service_hub)
#   make check CXX=clang++

CXX = g++
CXXFLAGS = -O1 -W -Werror -std=c++17 -I../../reflector -I.

TESTS = t_station_table t_private_pool t_slot_owner t_message_state t_dmr_relay t_dmr_data t_dmr_text t_dmr_exchange t_dmr_location t_aprs_stations t_aprs_messages t_conn_log t_private_ids t_access_rules t_access_answers t_service_message t_service_pacer t_login_pause t_link_logins t_service_hub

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

t_dmr_location : t_dmr_location.cpp $(DMR_EXCHANGE) $(addprefix ../../reflector/,DmrLocation.cpp DmrLocation.h AprsPacket.cpp AprsPacket.h DmrExchange.h DmrText.h) dmr_bursts.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_dmr_location.cpp $(addprefix ../../reflector/,DmrLocation.cpp AprsPacket.cpp) $(DMR_EXCHANGE)

t_aprs_messages : t_aprs_messages.cpp $(addprefix ../../reflector/,AprsMessages.cpp AprsMessages.h AprsPacket.cpp AprsPacket.h) check.h
	$(CXX) $(CXXFLAGS) -o $@ t_aprs_messages.cpp $(addprefix ../../reflector/,AprsMessages.cpp AprsPacket.cpp)

APRS_STATIONS = $(addprefix ../../reflector/,AprsStations.cpp ListFile.cpp)
t_aprs_stations : t_aprs_stations.cpp $(APRS_STATIONS) $(addprefix ../../reflector/,AprsStations.h DmrExchange.h ListFile.h) check.h
	$(CXX) $(CXXFLAGS) -o $@ t_aprs_stations.cpp $(APRS_STATIONS)

t_conn_log : t_conn_log.cpp ../../reflector/ConnLog.h ../../reflector/PrivateCode.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_conn_log.cpp

t_private_ids : t_private_ids.cpp ../../reflector/PrivateIds.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_private_ids.cpp

t_access_rules : t_access_rules.cpp ../../reflector/AccessRules.cpp ../../reflector/AccessRules.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_access_rules.cpp ../../reflector/AccessRules.cpp

t_access_answers : t_access_answers.cpp ../../reflector/AccessAnswers.h ../../reflector/AccessRules.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_access_answers.cpp

t_service_message : t_service_message.cpp ../../reflector/ServiceMessage.cpp ../../reflector/ServiceMessage.h ../../reflector/StationTable.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_service_message.cpp ../../reflector/ServiceMessage.cpp

t_service_pacer : t_service_pacer.cpp ../../reflector/ServicePacer.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_service_pacer.cpp

t_login_pause : t_login_pause.cpp ../../reflector/LoginPause.h check.h
	$(CXX) $(CXXFLAGS) -o $@ t_login_pause.cpp

t_link_logins : t_link_logins.cpp $(addprefix ../../reflector/,LinkLogins.cpp LinkLogins.h ListFile.cpp ListFile.h) check.h
	$(CXX) $(CXXFLAGS) -o $@ t_link_logins.cpp ../../reflector/LinkLogins.cpp ../../reflector/AccessRules.cpp ../../reflector/ListFile.cpp

# the one with urfd's headers and configuration, a listener of its own (needs the libraries' headers)
SERVICE_HUB = $(addprefix ../../reflector/,ServiceHub.cpp ServiceMessage.cpp RejectLog.cpp Version.cpp Configure.cpp CurlGet.cpp ExternalIp.cpp AccessRules.cpp AprsStations.cpp ListFile.cpp)
t_service_hub : t_service_hub.cpp $(SERVICE_HUB) $(addprefix ../../reflector/,ServiceHub.h ServiceMessage.h LoginPause.h) check.h
	$(CXX) $(CXXFLAGS) -DNO_DHT -o $@ t_service_hub.cpp $(SERVICE_HUB) -pthread -lcurl

# the [Private], [Access], [APRS] and [Service.<id>] sections need reflector/inicheck, built beforehand
INICHECK = ../../reflector/inicheck

check : $(TESTS)
	@for t in $(TESTS); do ./$$t || exit 1; done
	@./inicheck_ini.sh $(INICHECK)
	@./inicheck_private.sh $(INICHECK)
	@./inicheck_access.sh $(INICHECK)
	@./inicheck_service.sh $(INICHECK)
	@./inicheck_aprs.sh $(INICHECK)
	@echo all checks passed

clean :
	$(RM) $(TESTS)

.PHONY : all check clean
