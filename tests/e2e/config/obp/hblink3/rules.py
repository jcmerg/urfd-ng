# HBlink3 bridges of the obp group: TG 9001 hotspot A (TS1) <-> OpenBridge,
# TG 9002 hotspot B (TS2) <-> OpenBridge, TG 2621 on hotspot A only (not on the bridge)
BRIDGES = {
    '9001': [
        {'SYSTEM': 'MASTER-A', 'TS': 1, 'TGID': 9001, 'ACTIVE': True, 'TIMEOUT': 2, 'TO_TYPE': 'NONE', 'ON': [], 'OFF': [], 'RESET': []},
        {'SYSTEM': 'OBP-1',    'TS': 1, 'TGID': 9001, 'ACTIVE': True, 'TIMEOUT': 2, 'TO_TYPE': 'NONE', 'ON': [], 'OFF': [], 'RESET': []},
    ],
    '9002': [
        {'SYSTEM': 'MASTER-B', 'TS': 2, 'TGID': 9002, 'ACTIVE': True, 'TIMEOUT': 2, 'TO_TYPE': 'NONE', 'ON': [], 'OFF': [], 'RESET': []},
        {'SYSTEM': 'OBP-1',    'TS': 1, 'TGID': 9002, 'ACTIVE': True, 'TIMEOUT': 2, 'TO_TYPE': 'NONE', 'ON': [], 'OFF': [], 'RESET': []},
    ],
}
UNIT = []
