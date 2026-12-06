"""Group dcsunknown: a DCS header from an address without a DCS client (an unlinked sender, or a linked
station whose NAT changed the source port) must not stop the reflector. Up to urfd 4.43.8 the second client
lookup in CDcsProtocol::OnDvHeaderPacketIn locked the clients' std::mutex a second time on the same thread:
the DCS thread hung holding the clients and every other thread that needed them hung behind it."""
import json
import os
import socket
import struct
import time

from clients.dstar import NULL_AMBE, DExtraClient, DStarHeader, module_cs

URFD_A = os.environ["URFD_A"]
OUT = "/e2e/out/results/dcsunknown"


def dcs_header_packet(sid, module="S"):
    hdr = DStarHeader(my="DL1AAA", ur="CQCQCQ", rpt1=module_cs("DL1AAA", "B"),
                      rpt2=module_cs("URF001", module)).pack()
    p = b"0001" + hdr[:39] + struct.pack("<H", sid) + bytes([0]) + NULL_AMBE + b"\x55\x2d\x16"
    p += bytes([0, 0, 0, 0x01])
    return p.ljust(100, b"\x00")


def test_unknown_dcs_header_does_not_hang():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    for i in range(3):
        s.sendto(dcs_header_packet(0x4242 + i), (URFD_A, 30051))
        time.sleep(0.1)
    s.close()
    time.sleep(1)

    # a DExtra link needs the clients: it is refused or unanswered while they hang
    results = []
    for i in range(2):
        c = DExtraClient(URFD_A, callsign="DL1BBB", module="S", gw_module="C")
        try:
            c.connect(timeout=5)
            results.append(True)
        except Exception as e:
            results.append(repr(e))
        finally:
            try:
                c.disconnect()
            except Exception:
                pass
        time.sleep(1)

    os.makedirs(OUT, exist_ok=True)
    json.dump({"dextra_links": results}, open(f"{OUT}/test_unknown_dcs_header_does_not_hang.json", "w"),
              indent=1)
    assert results == [True, True], results
